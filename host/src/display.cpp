// The window and presentation (display.hpp).
//
// Each present draws into the window's image (or, headless, the target)
// with dynamic rendering: first the passes the settings ask for on the
// picture itself (post.hpp: SMAA, FSR 1), then black, the picture through its
// look in the rectangle the scaling gives, and the overlay. One present is in
// flight at a time (the fence is waited for before the next is recorded), so
// the one descriptor set is rewritten for each.
#include "qilin/host/game_mode.hpp"
#include "qilin/host/window_watch.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/device_names.hpp"
#include "qilin/host/gamepad_map.hpp"
#include "qilin/host/file_worker.hpp"
#include "qilin/host/linux_pads.hpp"
#include "qilin/host/refresh_rate.hpp"
#include "qilin/host/rumble.hpp"
#include "qilin/host/controller_history.hpp"
#include "qilin/host/analog.hpp"
#include "qilin/host/wheel.hpp"
#include <array>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <string_view>
#include <cmath>
#include <ctime>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <utility>
#if defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#endif

#if defined(__APPLE__) && !defined(QILIN_IOS)
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#include "qilin/host/pacing.hpp"
#include "qilin/host/pause_rest.hpp"
#include "qilin/host/precise_sleep.hpp"
#include "qilin/host/viewport.hpp"
#include "qilin/host/vulkan.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/system.hpp"
#include "post.hpp"
#include "shaders.inc"

namespace qilin::host {
namespace {
constexpr rt::flight::Stage kDisplayWait{"the display, for an image to draw the next picture in", rt::flight::Kind::wait},
    kPresent{"showing the picture", rt::flight::Kind::work};
}  // namespace

namespace {
uint32_t stick_direction(unsigned axis, int value, unsigned threshold) {
    if (axis >= kStickButtons.size()) return 0;
    if (!axis_pressed(std::abs(value), threshold, false)) return 0;
    return value < 0 ? kStickButtons[axis].negative : kStickButtons[axis].positive;
}

bool accepts_event(const SDL_Event& event, SDL_WindowID window) {
    if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
        return event.window.windowID == window;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: return event.key.windowID == window;
    case SDL_EVENT_TEXT_INPUT: return event.text.windowID == window;
    case SDL_EVENT_TEXT_EDITING: return event.edit.windowID == window;
    case SDL_EVENT_TEXT_EDITING_CANDIDATES: return event.edit_candidates.windowID == window;
    case SDL_EVENT_MOUSE_MOTION: return event.motion.windowID == window;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: return event.button.windowID == window;
    case SDL_EVENT_MOUSE_WHEEL: return event.wheel.windowID == window;
    default: return true;
    }
}

bool requires_focus(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_TEXT_EDITING:
    case SDL_EVENT_TEXT_EDITING_CANDIDATES:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION: return true;
    default: return false;
    }
}

// Whether the player is there (rest_screen). Not a stick that trembles at rest, a controller's battery or the like.
bool by_player(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: return std::abs(int(event.gaxis.value)) >= 16000;  // (pushed half over)
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
    case SDL_EVENT_JOYSTICK_HAT_MOTION:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_DID_ENTER_FOREGROUND: return true;  // (back from the screen's rest: lit for another minute)
    default: return false;
    }
}

constexpr VkFormat kFrameFormat = VK_FORMAT_R8G8B8A8_UNORM;

std::atomic<bool> g_surface_renewed{false};  // (Display::surface_renewed)
std::atomic<bool> g_app_away{false};         // the app is in the background (app_event_watch)

#if !defined(QILIN_IOS)
// (VK_NULL_HANDLE: none to be had.)
VkSurfaceKHR try_sdl_surface(VkInstance instance, void* window) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    g_surface_renewed.store(false);  // (before the window is looked at: one told of later is made anew again)
    return SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(window), instance, nullptr, &s) ? s : VK_NULL_HANDLE;
}
// Left as the game starts (Android): nothing to draw on, and nothing tried, until the app is in front again.
void wait_out_background() {
#if defined(QILIN_ANDROID)
    while (g_app_away.load()) {
        SDL_PumpEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#endif
}
// (None: Gpu::create asks again for a while.)
VkSurfaceKHR make_sdl_surface(VkInstance instance, void* window) {
#if defined(QILIN_ANDROID)
    SDL_PumpEvents();  // (the word that the app was left comes with them)
#endif
    wait_out_background();
    const VkSurfaceKHR s = try_sdl_surface(instance, window);
    static bool said = false;
    if (!s && !std::exchange(said, true)) note("no Vulkan surface for the window: %s", SDL_GetError());
    return s;
}
#else
// iPadOS and iOS: the window is a Metal one, and its surface is made from its
// layer here, so SDL never looks for a Vulkan library of its own (MoltenVK
// is linked in, and SDL's search would find volk's names first). A surface
// made again (recreate_surface) uses the same view.
SDL_MetalView g_metal_view = nullptr;
VkSurfaceKHR make_sdl_surface(VkInstance instance, void* window) {
    if (!g_metal_view) g_metal_view = SDL_Metal_CreateView(static_cast<SDL_Window*>(window));
    if (!g_metal_view) die("cannot make a Metal view for the window: %s", SDL_GetError());
    VkMetalSurfaceCreateInfoEXT ci{VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    ci.pLayer = static_cast<const CAMetalLayer*>(SDL_Metal_GetLayer(g_metal_view));
    if (!ci.pLayer) die("the window's Metal view has no layer: %s", SDL_GetError());
    VkSurfaceKHR s = VK_NULL_HANDLE;
    check(vkCreateMetalSurfaceEXT(instance, &ci, nullptr, &s), "vkCreateMetalSurfaceEXT");
    return s;
}
VkSurfaceKHR try_sdl_surface(VkInstance instance, void* window) { return make_sdl_surface(instance, window); }
void wait_out_background() {}
#endif

void need_format(const Gpu& gpu, VkFormat f, VkFormatFeatureFlags want, const char* what) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(gpu.physical, f, &p);
    if ((p.optimalTilingFeatures & want) != want) die("%s: the GPU can't use format %d for that", what, static_cast<int>(f));
}

struct Push {
    float lines[2];
    float scanlines, mask;
    float rows[3][4], power;  // the player's colours (post/grade.glsl)
};
static_assert(sizeof(Push) == 68);

VkShaderModule module(const Gpu& gpu, const uint32_t* words, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = words;
    VkShaderModule m;
    check(vkCreateShaderModule(gpu.device, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

// What the console says about controllers, so a player can see what SDL found.
#if defined(__APPLE__) && !defined(QILIN_IOS)
// App Nap slows a program whose window is covered or on another desktop: its timers come late, its sound breaks
// up. The system is told that the game is at work and its timing matters (the Mac's own sleep stays allowed).
void keep_from_napping() {
    const auto send = [](id to, const char* what) { return reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(to, sel_registerName(what)); };
    const id info = send(reinterpret_cast<id>(objc_getClass("NSProcessInfo")), "processInfo");
    const id why = reinterpret_cast<id (*)(id, SEL, const char*)>(objc_msgSend)(reinterpret_cast<id>(objc_getClass("NSString")),
                                                                               sel_registerName("stringWithUTF8String:"), "a game is running");
    // NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
    const id activity = reinterpret_cast<id (*)(id, SEL, uint64_t, id)>(objc_msgSend)(
        info, sel_registerName("beginActivityWithOptions:reason:"), 0x00FFFFFFull | 0xFF00000000ull, why);
    if (activity) send(activity, "retain");  // for as long as the program runs
}
#endif
void say(const char* format, ...) {
    va_list a;
    va_start(a, format);
    std::fputs("mkdd: ", stderr);
    std::vfprintf(stderr, format, a);
    std::fputc('\n', stderr);
    va_end(a);
    std::fflush(stderr);
}

// Every joystick SDL sees, and whether it knows its layout (a gamepad).
void list_controllers() {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (n == 0) say("controllers: none found (keyboard and mouse only). One plugged in later is picked up.");
    for (int i = 0; i < n; ++i) {
        const char* name = SDL_GetJoystickNameForID(ids[i]);
        const bool wheel = SDL_GetJoystickTypeForID(ids[i]) == SDL_JOYSTICK_TYPE_WHEEL;
        say("controllers: \"%s\" (vendor %04x, product %04x)%s", name ? name : "?", SDL_GetJoystickVendorForID(ids[i]),
            SDL_GetJoystickProductForID(ids[i]),
            SDL_IsGamepad(ids[i]) ? (wheel ? ": a steering wheel" : "")
            : wheel ? ": a steering wheel, given a layout of its own when it is opened"
                    : ": SDL doesn't know its button layout, so it can't be used as a pad (its line in a "
                      "gamecontrollerdb.txt next to the program gives it one)");
    }
    SDL_free(ids);
    for (const std::string& name : refused_pads())
        say("controllers: \"%s\" is there, but this user may not read it: install the package steam-devices (or its udev rules), "
            "then connect the controller again", name.c_str());
}

// Every display with its name as the settings keep it: SDL's, and where displays share one (two
// monitors of the same model), " (2)", " (3)" ... after the second's and later ones', so that each
// can be chosen (by its name alone, the first was always the one taken).
std::vector<std::pair<SDL_DisplayID, std::string>> named_displays() {
    std::vector<std::pair<SDL_DisplayID, std::string>> out;
    int n = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
        std::vector<std::string> raw;
        for (int i = 0; i < n; ++i) {
            const char* name = SDL_GetDisplayName(ids[i]);
            raw.emplace_back(name ? name : "");
        }
        auto names = distinct_device_names(raw);
        for (int i = 0; i < n; ++i)
            if (!names[i].empty()) out.emplace_back(ids[i], std::move(names[i]));
        SDL_free(ids);
    }
    return out;
}

SDL_DisplayID display_named(const std::string& name, bool fallback = true) {
    if (name.empty()) return SDL_GetPrimaryDisplay();
    SDL_DisplayID found = 0;
    for (const auto& [id, named] : named_displays())
        if (!found && named == name) found = id;
    if (!found) {
        if (!fallback) return 0;
        SDL_Log("the settings' display \"%s\" isn't connected: using the main one", name.c_str());
        return SDL_GetPrimaryDisplay();
    }
    return found;
}
}  // namespace

// The controllers Linux lists that this user may not read (linux_pads.hpp; from Grabbed by the
// Ghoulies QilinRecomp): SDL doesn't mention them. None elsewhere, and none while SDL has any
// controller (one it reads another way, through its hidraw device, is there all the same).
std::vector<std::string> refused_pads() {
    std::vector<std::string> refused;
#if defined(__linux__) && !defined(__ANDROID__)
    int count = 0;
    SDL_free(SDL_GetJoysticks(&count));
    if (count > 0) return refused;
    std::string list;
    if (std::FILE* const f = std::fopen("/proc/bus/input/devices", "r")) {  // (no size to read it by)
        char part[4096];
        for (size_t got; (got = std::fread(part, 1, sizeof part, f)) > 0;) list.append(part, got);
        std::fclose(f);
    }
    for (const ListedPad& pad : listed_pads(list))
        if (access(("/dev/input/" + pad.event).c_str(), R_OK) != 0 && errno == EACCES &&
            std::find(refused.begin(), refused.end(), pad.name) == refused.end())
            refused.push_back(pad.name);
#endif
    return refused;
}

struct Display::Impl {
    std::array<bool, SDL_SCANCODE_COUNT> tapped_keys{};
    std::array<bool, SDL_SCANCODE_COUNT> consumed_keys{};
    SDL_MouseButtonFlags consumed_mouse = 0;
    SDL_MouseButtonFlags menu_mouse_buttons = 0;
    uint32_t menu_pad_buttons = 0;
    std::array<bool, SDL_SCANCODE_COUNT> game_keys{};

    Options options;
    Picture picture;
    SDL_Window* window = nullptr;
    // The system's cursor hides after three seconds without the mouse over the focused window.
    uint64_t cursor_activity_at = 0;
    bool cursor_idle_hidden = false;
    void show_idle_cursor(bool hidden) {
        if (hidden == cursor_idle_hidden) return;
        if (hidden ? SDL_HideCursor() : SDL_ShowCursor()) cursor_idle_hidden = hidden;
    }
    void cursor_activity() {
        cursor_activity_at = SDL_GetTicks();
        show_idle_cursor(false);
    }
    void update_idle_cursor(bool has_focus) {
        const uint64_t now = SDL_GetTicks();
        const bool over = has_focus && SDL_GetMouseFocus() == window;
        const bool held = SDL_GetMouseState(nullptr, nullptr) != 0;
        if (!over || held) cursor_activity_at = now;
        show_idle_cursor(over && !held && now - cursor_activity_at >= 3000);
    }
    Gpu gpu;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swap_format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> swap_images;
    std::vector<VkImageView> swap_views;
    std::vector<VkSemaphore> rendered;  // one per swapchain image
    // Gpu::present_fences: each image's last present's fence, so that its `rendered` semaphore is
    // signalled again, or destroyed with the old swapchain, only once that present is done with it.
    // Without them (or once one doesn't come: bounded, then off) the device's idleness stands in.
    std::vector<VkFence> presented;
    bool present_fences = false;
    // What the surface offers, asked once a surface (and again when the display or its mode changes):
    // each question goes to the driver and the window system, and a window dragged larger asked them all
    // at every step.
    std::vector<VkSurfaceFormatKHR> surface_formats;
    std::vector<VkPresentModeKHR> surface_modes;
    void forget_surface() { surface_formats.clear(), surface_modes.clear(); }
    // The mode presented with, and those this swapchain can go to without another one
    // (VK_KHR_swapchain_maintenance1): vsync switched in the menu, or by the unlimited frame rate,
    // took a new swapchain, with a wait for the whole GPU and a picture or two lost.
    VkPresentModeKHR mode_now = VK_PRESENT_MODE_FIFO_KHR;
    std::vector<VkPresentModeKHR> switchable;
    VkPresentModeKHR wanted_mode() const { return present_mode(surface_modes, picture.vsync, picture.variable_refresh); }
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkFence done = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    Buffer staging;
    Image frame;      // the uploaded frame
    Image target;     // headless: what's presented
    bool need_rebuild = false;
    bool check_size = false;  // the window may have another size: a new swapchain only if it has
    bool fullscreen_changed = false;  // (take_fullscreen_changed)
    // iPadOS: the app isn't in front (in the background, or another app's
    // or the system's view over it). Nothing is drawn or submitted then.
    bool background = false;
    bool surface_stale = false;           // back in front on Android, where the window is another one
    std::atomic<bool> low_memory{false};  // (take_low_memory)
    // The system's word on the app itself (app_event_watch), and what is done as it goes (set_background_step).
    std::thread::id loop_thread;  // the one that made the window: SDL's events come on it, inside poll
    bool app_watched = false;
    std::function<void()> on_background;
    static bool SDLCALL app_event_watch(void* user, SDL_Event* event);
    void finish_submitted();
    // Rebuilds for a suboptimal swapchain since the window last changed size:
    // a few, then it is used as it is (a surface that stays suboptimal would
    // otherwise cost a rebuild, with a wait for the GPU, every frame).
    unsigned suboptimal_rebuilds = 0;
    SurfaceTries surface_tries;  // the surface lost, without a present between (display.hpp)
    int refuse_swapchains = 0;  // (tests)
    int lose_surfaces = 0;      // (tests)
    int refuse_acquires = 0, refuse_presents = 0;  // (tests)
    FailingFor window_refused;                     // other errors of the window's surface and images (refused)
    PassStamps stamps;          // measure_passes
    FailingFor swapchain_refused;                  // vkCreateSwapchainKHR's refusals (build_swapchain)
    ShowWatch watch;                               // pictures that don't reach the window, for the log
    std::string rebuild_why = "it was asked for";  // the answer that had the swapchain made again
    // A picture that didn't reach the window, for the log.
    bool not_shown(const char* why) {
        if (const std::string said = watch.missed(std::chrono::steady_clock::now(), why); !said.empty()) note("display: %s", said.c_str());
        return false;
    }
    std::chrono::steady_clock::time_point hidden_next{};  // minimised: the next present's time
    bool acquire_stuck = false;  // the last acquire got no image in time (show)
    // With vsync and VK_KHR_present_wait: each present has an id, and the next
    // frame waits until the one before is on screen, so at most one waits in
    // the queue (a frame less latency than a full FIFO queue). 0: none yet on
    // this swapchain.
    uint64_t present_id = 0, waitable_id = 0;
    bool still = false;  // present_again's picture: the last one, untouched
    // When pictures reach the screen (seen_vblank), and the refresh by the display's mode, looked at now and then.
    VblankClock vblanks;
    double refresh_ns = 0;
    uint64_t refresh_asked = 0, next_look = 0;  // presents: when that was, and the next one waited for or asked about
    unsigned unseen = 0;                        // looks in a row that saw nothing
    void reset_vblank_clock() {
        vblanks.forget();
        refresh_ns = 0;
        refresh_asked = next_look = 0;
        unseen = 0;
    }
    uint64_t input_at = 0;  // SDL_GetTicksNS of the player's last event (by_player)
    bool paused = false;    // the last picture shown was present_again's
    bool resting = false;   // the screen may go dark
    PauseRest pause_rest;
    // SDL keeps the screen lit for as long as a game has a window: a minute into a pause without the player
    // (pause_rest.hpp) the system's own screen settings apply again.
    void rest_screen() {
        const bool rest = pause_rest.may(SDL_GetTicksNS(), input_at, paused);
        if (rest != std::exchange(resting, rest)) rest ? SDL_EnableScreenSaver() : SDL_DisableScreenSaver();
    }
    static uint64_t steady_ns() {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    void saw_picture(uint64_t at_ns) {
        if (present_id >= refresh_asked) {  // (the display may be another one, or in another mode)
            refresh_asked = present_id + 120;
            refresh_ns = 0;
            if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window))) {
                const DisplayRefresh r = display_refresh(m->refresh_rate_numerator, m->refresh_rate_denominator, m->refresh_rate);
                if (r.num && r.den) refresh_ns = 1e9 * double(r.den) / double(r.num);
            }
        }
        if (refresh_ns > 0) vblanks.saw(at_ns, refresh_ns);
        unseen = 0;
    }
    // After a present with vsync: when it, or those before it, reached the screen. Windows tells its vblanks itself.
    void look_for_vblank(uint64_t id) {
#if !defined(_WIN32)
        if (mode_now != VK_PRESENT_MODE_FIFO_KHR || id < next_look) return;
        if (gpu.display_timing) {
            next_look = id + 8;
            VkPastPresentationTimingGOOGLE past[16];
            uint32_t n = uint32_t(std::size(past));
            const VkResult r = vkGetPastPresentationTimingGOOGLE(gpu.device, swapchain, &n, past);
            if (r != VK_SUCCESS && r != VK_INCOMPLETE) return;
            uint64_t moved = 0;
#if defined(__APPLE__)
            moved = steady_ns() - clock_gettime_nsec_np(CLOCK_UPTIME_RAW);  // (Metal's times don't count the Mac's sleep)
#endif
            for (uint32_t i = 0; i < n; ++i)
                if (past[i].actualPresentTime) saw_picture(past[i].actualPresentTime + moved);
            return;
        }
        if (!gpu.present_wait || unseen > 32) return;
        // Waited for now and then, less than a refresh: the next picture is some way off yet. (Not where the
        // wait before each present, show's, told it lately.)
        const uint64_t from = steady_ns();
        const bool lately = vblanks.sightings() >= 8 && from - vblanks.last_seen_ns() < 500'000'000;
        next_look = id + (lately || vblanks.steady(from) ? 30 : 5);
        if (lately) return;
        const VkResult r = vkWaitForPresentKHR(gpu.device, swapchain, id, 14'000'000);
        const uint64_t now = steady_ns();
        if (r == VK_SUCCESS && now - from > 200'000) saw_picture(now);  // (sooner: it was there before we looked)
        else ++unseen;
#else
        (void)id;
#endif
    }
    PresentStats present_stats;
    uint32_t buttons = 0;
    struct Pad {
        static constexpr size_t kNoPress = std::numeric_limits<size_t>::max();
        SDL_Gamepad* pad = nullptr;
        SDL_JoystickID id = 0;
        uint32_t mapping_revision = 0;
        std::string key;
        uint32_t tapped = 0;
        int trigger_tap_l = 0, trigger_tap_r = 0;
        uint32_t analog_held = 0;
        RumbleOutput rumble;
        bool tilt = false;  // its accelerometer is on (want_tilt)
        PadState state;
        uint32_t join_blocked = 0;
        bool join_gate_at_poll_start = false;
        bool pressed = false;  // a button seen since it was opened (said once; it has joined)
        size_t first_press = kNoPress;  // first qualifying event in this poll
        uint32_t consumed_buttons = 0, consumed_axes = 0, menu_tapped = 0;
        uint32_t menu_buttons = 0;  // current inputs owned by the menu, as of the last focused poll
        bool remap_needs_release = false;
        std::array<uint32_t, 4> faces{kPadA, kPadB, kPadX, kPadY};  // south, east, west, north (pad_faces)
        bool wheel = false;  // a steering wheel (wheel.hpp)
        // Its force feedback (wheel_force): a constant force effect, made the first time it's asked.
        SDL_Haptic* haptic = nullptr;
        int effect = -1;
        bool haptic_unsupported = false, effect_running = false, cartesian_force = false;
        bool force_create_failed = false;
        Sint16 force = 0;
        uint64_t force_retry_at = 0;
    };
    std::vector<Pad> pads;                // every controller, as opened
    std::array<Pad*, kPlayerPlaces> port_pads{};
    std::array<std::string, kPlayerPlaces> departed_players{};
    bool port_pads_current = false;
    uint64_t next_pad_scan = 0;
    bool pad_topology_changed = false;
    // Controllers SDL lists but can't open (held by another program, say): tried again at each
    // scan, a second apart, but said once, not every second.
    std::vector<SDL_JoystickID> unopenable;
    unsigned stick_threshold = 50, trigger_threshold = 50, rumble_strength = 100;
    std::array<std::string, kPlayerPlaces> selected;
    std::vector<std::string> joined;   // in the order each first had a button pressed
    ControllerPaths last_paths;
    std::shared_ptr<std::atomic<bool>> controller_history_warned = std::make_shared<std::atomic<bool>>(false);
    bool log_input = false;    // MKDD_INPUT_LOG: every change of the buttons
    uint32_t logged = 0;

    std::vector<SDL_JoystickID> unopenable_wheels;
    // A steering wheel SDL lists only as a joystick: its layout made from what it has, so that it
    // is a pad like any other. True if it now is one.
    bool map_wheel(SDL_JoystickID id) {
        if (SDL_IsGamepad(id)) return true;
        if (SDL_GetJoystickTypeForID(id) != SDL_JOYSTICK_TYPE_WHEEL) return false;
        const auto warn_once = [&] {
            if (std::find(unopenable_wheels.begin(), unopenable_wheels.end(), id) != unopenable_wheels.end()) return false;
            unopenable_wheels.push_back(id);
            return true;
        };
        SDL_Joystick* j = SDL_OpenJoystick(id);
        if (!j) {
            if (warn_once()) say("controllers: can't open the steering wheel \"%s\": %s", SDL_GetJoystickNameForID(id) ? SDL_GetJoystickNameForID(id) : "?",
                                 SDL_GetError());
            return false;
        }
        const int axes = std::max(SDL_GetNumJoystickAxes(j), 0), button_count = std::max(SDL_GetNumJoystickButtons(j), 0);
        const int hats = std::max(SDL_GetNumJoystickHats(j), 0);
        std::vector<int16_t> rest(size_t(axes), 0);
        for (int a = 0; a < axes; ++a) {
            Sint16 v = 0;
            rest[size_t(a)] = SDL_GetJoystickAxisInitialState(j, a, &v) ? v : SDL_GetJoystickAxis(j, a);
        }
        const char* name = SDL_GetJoystickName(j);
        const std::string wheel_name = name ? name : "";
        SDL_CloseJoystick(j);
        char guid[33]{};
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
        const std::string line = wheel_mapping(guid, wheel_name, axes, button_count, hats, rest);
        if (SDL_AddGamepadMapping(line.c_str()) < 0 || !SDL_IsGamepad(id)) {
            if (warn_once()) say("controllers: the steering wheel \"%s\" can't be given a layout: %s", wheel_name.c_str(), SDL_GetError());
            return false;
        }
        std::erase(unopenable_wheels, id);
        say("controllers: \"%s\" is a steering wheel (%d axes, %d buttons): the wheel steers, its pedals are the triggers "
            "(the settings' device = wheel makes it the game's own wheel)", wheel_name.c_str(), axes, button_count);
        return true;
    }
    void stop_force(Pad& pad) {
        if (pad.haptic && pad.effect >= 0 && pad.effect_running && !SDL_StopHapticEffect(pad.haptic, pad.effect)) {
            SDL_DestroyHapticEffect(pad.haptic, pad.effect);
            pad.effect = -1;
        }
        pad.effect_running = false;
        pad.force = 0;
    }

    // Every controller is played with: the first SDL lists can be a virtual pad or a wheel's base.
    void open_pad(SDL_JoystickID id) {
        for (const Pad& p : pads)
            if (p.id == id) return;
        SDL_Gamepad* pad = SDL_OpenGamepad(id);
        if (!pad) {
            if (std::find(unopenable.begin(), unopenable.end(), id) == unopenable.end()) {
                unopenable.push_back(id);
                say("controllers: can't open \"%s\": %s", SDL_GetGamepadNameForID(id) ? SDL_GetGamepadNameForID(id) : "?", SDL_GetError());
            }
            return;
        }
        std::erase(unopenable, id);
        char guid[33]{};
        SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof guid);
        const char* identity = SDL_GetGamepadSerial(pad);
        std::string key = std::string(guid) + ":s:";
        if (!identity || !*identity) { identity = SDL_GetGamepadName(pad); key = std::string(guid) + ":n:"; }
        // Hex keeps serials/paths safe in the ini format, including #, commas and spaces.
        constexpr char hex[] = "0123456789abcdef";
        if (identity) for (const unsigned char* at = reinterpret_cast<const unsigned char*>(identity); *at; ++at) {
            key += hex[*at >> 4]; key += hex[*at & 15];
        }
        std::vector<std::string> open;
        for (const Pad& existing : pads) open.push_back(existing.key);
        const char* path = SDL_GetGamepadPath(pad);
        const std::string token = path && *path ? controller_path_fingerprint(path) : std::string();
        key = controller_key(key, token.c_str(), open, last_paths);
        if (!token.empty()) last_paths[key] = token;
        Pad entry;
        entry.pad = pad; entry.id = id; entry.key = key;
        entry.faces = pad_faces(pad);
        entry.wheel = SDL_GetJoystickTypeForID(id) == SDL_JOYSTICK_TYPE_WHEEL;
        entry.pressed = std::find(joined.begin(), joined.end(), key) != joined.end();
        pads.push_back(std::move(entry));
        port_pads_current = false;
        pad_topology_changed = true;
        const char* name = SDL_GetGamepadName(pad);
        say("controllers: \"%s\" connected (press a button to check it)", name ? name : "a controller");
    }
    void close_pad(SDL_JoystickID id, bool record_disconnect = true) {
        std::erase(unopenable, id);  // unplugged before it could be opened: forget it
        for (size_t i = 0; i < pads.size(); ++i)
            if (pads[i].id == id) {
                if (record_disconnect) {
                    for (int place = 0; place < kPlayerPlaces; ++place) {
                        if (pad_at(place) == &pads[i] && departed_players[place].empty())
                            departed_players[place] = pads[i].key;
                    }
                }
                const char* name = SDL_GetGamepadName(pads[i].pad);
                say("controllers: \"%s\" disconnected", name ? name : "the controller");
                SDL_RumbleGamepad(pads[i].pad, 0, 0, 0);
                stop_force(pads[i]);
                if (pads[i].haptic) SDL_CloseHaptic(pads[i].haptic);
                SDL_CloseGamepad(pads[i].pad);
                pads.erase(pads.begin() + static_cast<std::ptrdiff_t>(i));
                port_pads_current = false;
                pad_topology_changed = true;
                return;
            }
    }
    void close_disconnected_pads() {
        for (size_t i = pads.size(); i > 0;) {
            --i;
            if (!SDL_GamepadConnected(pads[i].pad)) close_pad(pads[i].id);
        }
    }

    void remember_bound_controllers() {
        if (options.controller_history.empty()) return;
        ControllerPaths bound;
        for (const Pad& pad : pads) {
            if (std::find(selected.begin(), selected.end(), pad.key) == selected.end()) continue;
            const auto remembered = last_paths.find(pad.key);
            if (remembered != last_paths.end()) bound.insert(*remembered);
        }
        if (bound.empty()) return;
        file_writes().post([folder = options.controller_history, bound = std::move(bound), warned = controller_history_warned] {
            for (const auto& [key, path] : bound)
                if (!remember_controller_path(folder, key, path) && !warned->exchange(true, std::memory_order_relaxed))
                    rt::log("controllers: could not save the controller binding history");
            return std::string{};
        });
    }

    void refresh_gamepads(bool force_scan) {
        close_disconnected_pads();
        if (force_scan || SDL_GetTicks() >= next_pad_scan) open_all_pads();
        // A remove and add can describe the same controller changing modes.
        // Give it a chance to reclaim its identity before filling vacancies.
        if (!pad_topology_changed) return;
        pad_topology_changed = false;
        remember_bound_controllers();
        fill_automatic_places();
    }

    void open_all_pads() {
        next_pad_scan = SDL_GetTicks() + 1000;
        int n = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
            // An id SDL no longer lists is gone for good (SDL doesn't reuse them), even if its
            // removal event was missed.
            std::erase_if(unopenable, [&](SDL_JoystickID id) { return std::find(ids, ids + n, id) == ids + n; });
            for (int i = 0; i < n; ++i) open_pad(ids[i]);
            SDL_free(ids);
        }
        // Wheels plugged in before the start, or whose added event was missed: given their layout
        // (each then comes as a gamepad of its own).
        if (SDL_JoystickID* sticks = SDL_GetJoysticks(&n)) {
            std::erase_if(unopenable_wheels, [&](SDL_JoystickID id) { return std::find(sticks, sticks + n, id) == sticks + n; });
            for (int i = 0; i < n; ++i)
                if (!SDL_IsGamepad(sticks[i]) && map_wheel(sticks[i])) open_pad(sticks[i]);
            SDL_free(sticks);
        }
    }
    // The controller at a place (display.hpp, set_player_controllers).
    void fill_automatic_places() {
        port_pads_current = false;
        const auto automatic = [&](const std::string& key) {
            return std::find(selected.begin(), selected.end(), key) == selected.end();
        };
        const auto find_pad = [&](const std::string& key) {
            return std::find_if(pads.begin(), pads.end(), [&](const Pad& pad) { return pad.key == key; });
        };
        auto places = std::count(selected.begin(), selected.end(), std::string{});
        size_t first_waiting = 0;
        while (first_waiting != joined.size() && places > 0) {
            if (automatic(joined[first_waiting])) --places;
            ++first_waiting;
        }
        // Keep connected pads in place, and give each hole to the first waiting pad.
        for (size_t slot = 0; slot < first_waiting; ++slot) {
            if (!automatic(joined[slot]) || find_pad(joined[slot]) != pads.end()) continue;
            const auto waiting = std::find_if(joined.begin() + first_waiting, joined.end(), [&](const std::string& key) {
                return automatic(key) && find_pad(key) != pads.end();
            });
            if (waiting == joined.end()) break;
            joined[slot] = std::move(*waiting);
            joined.erase(waiting);
        }
    }

    void join_pad(const Pad& pad) {
        if (std::find(joined.begin(), joined.end(), pad.key) == joined.end()) {
            const auto automatic = [&](const std::string& key) {
                return std::find(selected.begin(), selected.end(), key) == selected.end();
            };
            auto places = std::count(selected.begin(), selected.end(), std::string{});
            auto vacancy = joined.end();
            if (automatic(pad.key)) {
                for (auto it = joined.begin(); it != joined.end() && places > 0; ++it) {
                    if (!automatic(*it)) continue;
                    --places;
                    if (std::none_of(pads.begin(), pads.end(), [&](const Pad& connected) { return connected.key == *it; })) {
                        vacancy = it;
                        break;
                    }
                }
            }
            if (vacancy == joined.end()) joined.push_back(pad.key);
            else *vacancy = pad.key;
        }
        fill_automatic_places();
    }
    Pad* pad_at(int place) {
        if (place < 0 || place >= kPlayerPlaces) return nullptr;
        if (!port_pads_current) {
            for (int p = 0; p < kPlayerPlaces; ++p) port_pads[static_cast<size_t>(p)] = find_pad_at(p);
            port_pads_current = true;
        }
        return port_pads[static_cast<size_t>(place)];
    }

    Pad* find_pad_at(int place) {
        const std::string* key = &selected[static_cast<size_t>(place)];
        // Saved bindings can contain duplicates. The first explicit port owns the pad.
        if (!key->empty() && std::find(selected.begin(), selected.begin() + place, *key) != selected.begin() + place)
            return nullptr;
        if (*key == "none") return nullptr;
        if (key->empty()) {
            // The automatic places before this one take the first to have joined.
            int automatic = 0;
            for (int before = 0; before < place; ++before)
                if (selected[static_cast<size_t>(before)].empty()) ++automatic;
            for (const std::string& joined_key : joined) {
                if (std::find(selected.begin(), selected.end(), joined_key) != selected.end()) continue;  // somebody's by name
                if (automatic-- == 0) { key = &joined_key; break; }
            }
        }
        if (key->empty()) return nullptr;
        for (Pad& pad : pads) if (pad.key == *key) return &pad;
        return nullptr;
    }

    float pic_x = 0, pic_y = 0, pic_w = 1, pic_h = 1;  // the picture's place, last present
    std::function<bool(const void*)> hook;
    // set_live_resize's step, and whether it is running (never re-entered: it presents, and a
    // present may pump the window's messages).
    std::function<void()> live_step;
    bool in_live_step = false;
    uint64_t live_at = 0;  // the last step's SDL_GetTicks
    SDL_EventFilter live_watch = nullptr;  // set_live_resize's event watch, once added
    std::function<void(VkCommandBuffer)> overlay;

    // The picture's drawing.
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;  // (set_pipeline_cache)
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
    // The looks' pipelines into images of one format, each made when it is first drawn with: the plain
    // look with its area filter, the CRT, and the plain one for a picture that isn't made smaller.
    enum : unsigned { kPlain, kCrt, kFlat, kBars, kLooks };
    struct Looks {
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkPipeline pipelines[2 * kLooks] = {};  // then those with the player's colours (Picture::brightness...)
    };
    Looks looks;
    Colours colours;  // colours_of(picture)
    VkPipeline look = VK_NULL_HANDLE;  // the next record's; null: the last pass before it draws (Post::Result::draws)
    VkPipeline bars = VK_NULL_HANDLE;  // ... and what the window's bare part is drawn with; null: black
    // The passes before the look, and a capture's own target (RGBA8 whatever the window's format) with its pipelines.
    Post post;
    Image shot;
    VkFormat shot_format = kFrameFormat;
    Looks shot_looks;
    Buffer shot_pixels;           // ... read back
    uint32_t shot_idle = 0;       // pictures since the last capture: its image and memory are given back after a while
    void drop_shot() {
        shot.destroy(gpu), shot_pixels.destroy(gpu);
        shot_idle = 0;
    }

    // What was shown last, for present_again.
    VkImage last_image = VK_NULL_HANDLE;  // null: the uploaded frame
    VkImageView last_view = VK_NULL_HANDLE;
    uint32_t last_w = 0, last_h = 0, last_lines = 0;
    float last_aspect = 4.0f / 3.0f;
    bool shown_any = false;
    bool capture_current = false;
    bool headless_pixels_ready = false;
    FrameTimes times;
    double field_hz = 59.94;  // the game's, which fullscreen's mode is chosen for
    SDL_DisplayID fullscreen_display = 0;  // the one its mode was chosen for
    std::string mode_note;  // what fullscreen chose, and why (even_mode)
    std::chrono::steady_clock::time_point last_new{};  // when the last new picture was presented
    bool counting = false;                            // last_new is set
    void count_new() {  // a new picture was presented
        paused = false;
        const auto now = std::chrono::steady_clock::now();
        if (counting) times.add(std::chrono::duration<double, std::milli>(now - last_new).count());
        last_new = now, counting = true;
    }

    bool show(VkImage src, VkImageView view, uint32_t sw, uint32_t sh, float aspect, uint32_t lines);

    void make_drawing() {
        VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 1;
        sli.pBindings = &b;
        check(vkCreateDescriptorSetLayout(gpu.device, &sli, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
        VkPushConstantRange pr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &set_layout;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &layout), "vkCreatePipelineLayout");
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 1;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &size;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &dpool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = dpool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout;
        check(vkAllocateDescriptorSets(gpu.device, &ai, &set), "vkAllocateDescriptorSets");
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &linear), "vkCreateSampler");
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &nearest), "vkCreateSampler");
    }

    // The graphics device and everything the display draws with (the window is there already).
    void make_device() {
        if (!window) {
            gpu = Gpu::create({}, false);
            target = Image::create(gpu, options.width, options.height, kFrameFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        } else {
#if defined(QILIN_IOS)
            static const char* const ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_METAL_SURFACE_EXTENSION_NAME};
            gpu = Gpu::create(ext, true, make_sdl_surface, window, &surface);
#else
            Uint32 n = 0;
            const char* const* ext = SDL_Vulkan_GetInstanceExtensions(&n);
            if (!ext) die("SDL has no Vulkan surface support here: %s", SDL_GetError());
            gpu = Gpu::create(std::span(ext, n), true, make_sdl_surface, window, &surface);
#endif
        }
        need_format(gpu, kFrameFormat, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT, "frames");
        make_drawing();
        post.create(gpu);
        present_fences = window && gpu.present_fences;
        if (window) {
            // An overlay still needs a format when there is no drawable extent.
            // (The window may change as the game starts: a phone turned round, the app left and opened again. Three tries one
            // right after the other were all it got.)
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            for (int attempt = 0; swap_format == VK_FORMAT_UNDEFINED && (attempt < 3 || std::chrono::steady_clock::now() < until); ++attempt) {
                if (attempt >= 3) {
#if defined(QILIN_ANDROID)
                    SDL_PumpEvents();
#endif
                    wait_out_background();
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                build_swapchain();
            }
            if (swap_format == VK_FORMAT_UNDEFINED) die("the window's surface did not provide a pixel format");
        } else {
            set_format(looks, kFrameFormat);
        }
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = gpu.family;
        check(vkCreateCommandPool(gpu.device, &pci, nullptr, &pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(gpu.device, &cai, &cmd), "vkAllocateCommandBuffers");
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        check(vkCreateSemaphore(gpu.device, &si, nullptr, &acquired), "vkCreateSemaphore");
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        check(vkCreateFence(gpu.device, &fi, nullptr, &done), "vkCreateFence");
    }
    // All of that given back. `lost`: the device is gone, and nothing on it is waited for (each wait would only say so again).
    void drop_device(bool lost) {
        if (gpu.device) {
            vkDeviceWaitIdle(gpu.device);  // (a lost device answers at once)
            staging.destroy(gpu), frame.destroy(gpu), target.destroy(gpu);
            drop_shot();
            post.destroy();
            set_format(looks, VK_FORMAT_UNDEFINED);
            set_format(shot_looks, VK_FORMAT_UNDEFINED);
            vkDestroySampler(gpu.device, linear, nullptr);
            vkDestroySampler(gpu.device, nearest, nullptr);
            vkDestroyDescriptorPool(gpu.device, dpool, nullptr);
            vkDestroyPipelineLayout(gpu.device, layout, nullptr);
            vkDestroyDescriptorSetLayout(gpu.device, set_layout, nullptr);
            stamps.destroy(gpu);
            if (!lost) wait_all_presented();
            for (VkFence f : presented) vkDestroyFence(gpu.device, f, nullptr);
            for (VkSemaphore s : rendered) vkDestroySemaphore(gpu.device, s, nullptr);
            vkDestroySemaphore(gpu.device, acquired, nullptr);
            vkDestroyFence(gpu.device, done, nullptr);
            vkDestroyCommandPool(gpu.device, pool, nullptr);
            destroy_views();
            if (swapchain) vkDestroySwapchainKHR(gpu.device, swapchain, nullptr);
        }
        if (surface) vkDestroySurfaceKHR(gpu.instance, surface, nullptr);
#if defined(QILIN_IOS)
        if (g_metal_view) SDL_Metal_DestroyView(g_metal_view);
        g_metal_view = nullptr;
#endif
        gpu.destroy();
        // As before the first device: nothing shown, nothing asked of a surface.
        linear = nearest = VK_NULL_HANDLE, dpool = VK_NULL_HANDLE, set = VK_NULL_HANDLE, layout = VK_NULL_HANDLE, set_layout = VK_NULL_HANDLE;
        presented.clear(), rendered.clear(), swap_images.clear(), switchable.clear();
        acquired = VK_NULL_HANDLE, done = VK_NULL_HANDLE, pool = VK_NULL_HANDLE, cmd = VK_NULL_HANDLE;
        swapchain = VK_NULL_HANDLE, surface = VK_NULL_HANDLE;
        swap_format = VK_FORMAT_UNDEFINED;
        extent = {};
        forget_surface();
        overlay = nullptr;
        pipeline_cache = VK_NULL_HANDLE;
        look = VK_NULL_HANDLE;
        last_image = VK_NULL_HANDLE, last_view = VK_NULL_HANDLE;
        shown_any = capture_current = headless_pixels_ready = false;
        acquire_stuck = need_rebuild = check_size = counting = still = false;
        present_id = waitable_id = 0;
        reset_vblank_clock();
        suboptimal_rebuilds = 0;
        swapchain_refused.worked();
        surface_tries.shown();
    }

    // The looks are drawn into images of `format` from now on.
    void set_format(Looks& of, VkFormat format) {
        if (format == of.format) return;
        for (VkPipeline& p : of.pipelines) {
            if (p) vkDestroyPipeline(gpu.device, p, nullptr);
            p = VK_NULL_HANDLE;
        }
        of.format = format;
    }
    VkPipeline look_pipeline(Looks& of, unsigned which) {
        VkPipeline& p = of.pipelines[which + (colours.any ? kLooks : 0u)];
        if (!p) p = build_pipeline(of.format, which, colours.any);
        return p;
    }
    VkPipeline build_pipeline(VkFormat format, unsigned which, bool graded) {
        const VkShaderModule vert = module(gpu, kPresentVert, sizeof kPresentVert);
        const VkShaderModule frag = which == kCrt    ? module(gpu, kCrtFrag, sizeof kCrtFrag)
                                    : which == kFlat ? module(gpu, kFlatFrag, sizeof kFlatFrag)
                                    : which == kBars ? module(gpu, kBarsFrag, sizeof kBarsFrag)
                                                     : module(gpu, kPlainFrag, sizeof kPlainFrag);
        VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                  {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[1].pName = "main";
        const Graded constant(graded);
        stages[1].pSpecializationInfo = &constant.info;
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &att;
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &format;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &ds;
        pci.layout = layout;
        VkPipeline p = VK_NULL_HANDLE;
        // (Once more without the saved pipelines, which may be what a driver stumbles over.)
        if (vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &p) != VK_SUCCESS)
            check(vkCreateGraphicsPipelines(gpu.device, VK_NULL_HANDLE, 1, &pci, nullptr, &p), "vkCreateGraphicsPipelines (the window's)");
        vkDestroyShaderModule(gpu.device, vert, nullptr);
        vkDestroyShaderModule(gpu.device, frag, nullptr);
        return p;
    }

    void destroy_views() {
        for (VkImageView v : swap_views) vkDestroyImageView(gpu.device, v, nullptr);
        swap_views.clear();
    }

    // The window's surface is gone (the display driver restarted, the window
    // moved to a display another adapter drives): a new one, and a swapchain
    // on it at the next present.
    // Waits for `fences` (some of `presented`) to be signalled: false, and the fences no longer used,
    // if they aren't within a second (a driver that never signals them).
    bool wait_presented(const VkFence* fences, uint32_t n) {
        if (!present_fences || n == 0) return false;
        const VkResult r = vkWaitForFences(gpu.device, n, fences, VK_TRUE, 1'000'000'000);
        if (r == VK_SUCCESS) return true;
        if (r != VK_TIMEOUT) check(r, "vkWaitForFences");
        present_fences = false;
        say("display: a present's fence never came: presents are no longer fenced");
        return false;
    }
    // Every present done with its semaphores (before they or the swapchain go).
    bool wait_all_presented() { return wait_presented(presented.data(), uint32_t(presented.size())); }
    // One signalled fence for each of `n` images.
    void make_present_fences(size_t n) {
        if (!present_fences) return;
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (; presented.size() > n; presented.pop_back()) vkDestroyFence(gpu.device, presented.back(), nullptr);
        while (presented.size() < n) check(vkCreateFence(gpu.device, &fi, nullptr, &presented.emplace_back()), "vkCreateFence");
    }

    void recreate_surface() {
        // (Waited out for half a minute, as in The Simpsons: Road Rage: a screen switched off, a remote
        // session or a display driver starting again takes the surface away several times in a row.)
        switch (surface_tries.lost(std::chrono::steady_clock::now())) {
        case SurfaceTries::Next::again: break;
        case SurfaceTries::Next::wait: std::this_thread::sleep_for(std::chrono::milliseconds(100)); break;
        case SurfaceTries::Next::give_up:
            die("the window's Vulkan surface was lost again and again for half a minute: the display driver may have stopped");
        }
        check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle before surface recreation");
        wait_all_presented();
        destroy_views();
        if (swapchain) vkDestroySwapchainKHR(gpu.device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
        forget_surface();
        reset_vblank_clock();
        if (surface) vkDestroySurfaceKHR(gpu.instance, surface, nullptr);
        need_rebuild = true;
        waitable_id = 0;
        // (None to be had while a display driver starts again: asked for at the next picture, build_swapchain.)
        surface = try_sdl_surface(gpu.instance, window);
        if (!surface) {
            if (surface_tries.count() == 1) note("the window's surface can't be made yet: %s", SDL_GetError());
            return;
        }
        VkBool32 can = VK_FALSE;
        const VkResult asked = lose_surfaces > 0 ? (--lose_surfaces, VK_ERROR_SURFACE_LOST_KHR)
                                                 : vkGetPhysicalDeviceSurfaceSupportKHR(gpu.physical, gpu.family, surface, &can);
        if (asked == VK_ERROR_SURFACE_LOST_KHR) {  // (gone again already: an app left as it comes back)
            vkDestroySurfaceKHR(gpu.instance, surface, nullptr);
            surface = VK_NULL_HANDLE;
            return;
        }
        if (refused(asked, "vkGetPhysicalDeviceSurfaceSupportKHR")) return;
        check(asked, "vkGetPhysicalDeviceSurfaceSupportKHR");
        if (!can) {
            note("%s can't present to the new surface: choosing a graphics device again", gpu.name.c_str());
            check(VK_ERROR_DEVICE_LOST, "the current graphics device cannot present to the window");
        }
        suboptimal_rebuilds = 0;
        if (surface_tries.count() <= 5) note("the window's surface was lost: made again");
        else if (surface_tries.count() == 6) note("the window's surface keeps being lost: trying for half a minute");
    }

    // Minimised, nothing is shown and a present returns at once: wait as a
    // 59.94 Hz display would, so the main loop doesn't spin (the menu, and
    // pictures between frames, are otherwise paced by the display).
    void wait_hidden() {
        constexpr auto kPeriod = std::chrono::nanoseconds(16'683'350);
        const auto now = std::chrono::steady_clock::now();
        hidden_next += kPeriod;
        if (hidden_next <= now) hidden_next = now + kPeriod;  // do not burst through missed ticks
        sleep_until(hidden_next);
    }

    // An error of the window's that is neither of the two Vulkan has for it (a phone maker's driver answers a window that is
    // going with VK_ERROR_UNKNOWN or VK_ERROR_INITIALIZATION_FAILED, say): this picture isn't shown, and the next asks for a new
    // surface, for ten seconds of such answers. Each ended the game at once.
    bool refused(VkResult result, const char* operation) {
        if (result >= VK_SUCCESS || result == VK_ERROR_DEVICE_LOST) return false;
        if (window_refused.failed(std::chrono::steady_clock::now()) > std::chrono::seconds(10)) check(result, operation);
        static int said = 0;
        if (said < 5) ++said, note("Vulkan: %s answered %s (%d): the window's images are made again", operation, result_name(result), static_cast<int>(result));
        need_rebuild = true, rebuild_why = result_name(result);
#if !defined(QILIN_IOS)
        surface_stale = true;
#endif
        return true;
    }

    bool surface_ready(VkResult result, const char* operation) {
        if (result == VK_ERROR_SURFACE_LOST_KHR) {
            recreate_surface();
            return false;
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_INCOMPLETE) {
            need_rebuild = true, rebuild_why = result_name(result);
            return false;
        }
        if (refused(result, operation)) return false;
        check(result, operation);
        return true;
    }

    // The size a swapchain on the window has, `w` x `h` pixels as the system says it is.
    static VkExtent2D extent_for(const VkSurfaceCapabilitiesKHR& caps, int w, int h) {
        if (caps.currentExtent.width != UINT32_MAX) return caps.currentExtent;
        const auto within = [](int v, uint32_t least, uint32_t most) { return std::clamp(static_cast<uint32_t>(v), least, most); };
        return {within(w, caps.minImageExtent.width, caps.maxImageExtent.width), within(h, caps.minImageExtent.height, caps.maxImageExtent.height)};
    }
    // Whether the window's images still have its size, after an event that may have changed it (a window
    // brought back from the taskbar, a scale of the desktop's that left it as it is): then they stay.
    // Should the system want others all the same, it says so at the next acquire or present.
    bool size_kept() {
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        return false;  // (the window's surface may be another one)
#else
        int w = 0, h = 0;
        VkSurfaceCapabilitiesKHR caps;
        if (!swapchain || !surface || !SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0 ||
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu.physical, surface, &caps) != VK_SUCCESS)
            return false;
        const VkExtent2D now = extent_for(caps, w, h);
        return now.width == extent.width && now.height == extent.height;
#endif
    }

    // The least images a swapchain needs for `mode`, and in `with` the modes it can go to from there
    // (VK_KHR_surface_maintenance1; `caps`' own count and none without it).
    uint32_t images_for(VkPresentModeKHR mode, const VkSurfaceCapabilitiesKHR& caps, std::vector<VkPresentModeKHR>* with) const {
        if (with) with->clear();
        if (!gpu.present_fences) return caps.minImageCount;
        VkSurfacePresentModeEXT one{VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_EXT};
        one.presentMode = mode;
        VkPhysicalDeviceSurfaceInfo2KHR info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, &one};
        info.surface = surface;
        VkPresentModeKHR modes[16];
        VkSurfacePresentModeCompatibilityEXT compatible{VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_EXT};
        compatible.presentModeCount = uint32_t(std::size(modes));
        compatible.pPresentModes = modes;
        VkSurfaceCapabilities2KHR caps2{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR};
        if (with) caps2.pNext = &compatible;
        const VkResult r = vkGetPhysicalDeviceSurfaceCapabilities2KHR(gpu.physical, &info, &caps2);
        if (r != VK_SUCCESS && r != VK_INCOMPLETE) return caps.minImageCount;
        if (with) with->assign(modes, modes + std::min<size_t>(compatible.presentModeCount, std::size(modes)));
        return std::max(caps.minImageCount, caps2.surfaceCapabilities.minImageCount);
    }

    bool build_swapchain() {
        need_rebuild = true;
        // (Android gives the window's surface a new one behind it each time the app comes back. Its own loader says that
        // the old one is lost; a phone maker's may refuse it in other ways, or show nothing.)
        if (std::exchange(surface_stale, false) || !surface) recreate_surface();
        if (!surface) return false;
        const VkExtent2D had = extent;
        VkSurfaceCapabilitiesKHR caps;
        if (!surface_ready(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu.physical, surface, &caps),
                           "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")) return false;
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) die("the window's surface can't be drawn into");
        uint32_t n = 0;
        if (surface_formats.empty()) {
            if (!surface_ready(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, nullptr), "vkGetPhysicalDeviceSurfaceFormatsKHR")) return false;
            std::vector<VkSurfaceFormatKHR> offered(n);
            if (n && !surface_ready(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, offered.data()), "vkGetPhysicalDeviceSurfaceFormatsKHR")) return false;
            if (!n) die("the window's surface offers no pixel format");
            offered.resize(n);
            surface_formats = std::move(offered);
        }
        const std::vector<VkSurfaceFormatKHR>& formats = surface_formats;
        VkSurfaceFormatKHR chosen = choose_surface_format(formats);
        // Keep the overlay format when available to avoid rebuilding its pipeline.
        if (overlay && swap_format != VK_FORMAT_UNDEFINED && chosen.format != swap_format) {
            const auto current = std::find_if(formats.begin(), formats.end(), [&](const auto& format) {
                return format.format == swap_format;
            });
            if (current != formats.end()) chosen = *current;
        }
        swap_format = chosen.format;
        need_format(gpu, swap_format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT, "the window's pixel format");
        int w = 0, h = 0;
        if (!SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0) return false;
        extent = extent_for(caps, w, h);
        if (!extent.width || !extent.height) return false;  // minimised
        if (surface_modes.empty()) {
            uint32_t mn = 0;
            if (!surface_ready(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &mn, nullptr), "vkGetPhysicalDeviceSurfacePresentModesKHR")) return false;
            std::vector<VkPresentModeKHR> offered(mn);
            if (mn && !surface_ready(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &mn, offered.data()), "vkGetPhysicalDeviceSurfacePresentModesKHR")) return false;
            if (!mn) die("the window's surface offers no present mode");
            offered.resize(mn);
            surface_modes = std::move(offered);
        }
        const VkPresentModeKHR mode = wanted_mode();
        VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sci.surface = surface;
        // The modes the settings can ask for later, of those the driver can change to on one swapchain.
        std::vector<VkPresentModeKHR> with;
        sci.minImageCount = images_for(mode, caps, &with);
        std::vector<VkPresentModeKHR> kept{mode};
        for (const VkPresentModeKHR m : {VK_PRESENT_MODE_FIFO_KHR, present_mode(surface_modes, false, false), present_mode(surface_modes, false, true)})
            if (std::find(with.begin(), with.end(), m) != with.end() && std::find(kept.begin(), kept.end(), m) == kept.end()) {
                const uint32_t images = images_for(m, caps, nullptr);
                if (caps.maxImageCount && images > caps.maxImageCount) continue;
                kept.push_back(m);
                sci.minImageCount = std::max(sci.minImageCount, images);
            }
        VkSwapchainPresentModesCreateInfoEXT all_modes{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_EXT};
        all_modes.presentModeCount = uint32_t(kept.size());
        all_modes.pPresentModes = kept.data();
        if (kept.size() > 1) sci.pNext = &all_modes;
        if (sci.minImageCount < (caps.maxImageCount ? caps.maxImageCount : UINT32_MAX)) ++sci.minImageCount;
        sci.imageFormat = chosen.format;
        sci.imageColorSpace = chosen.colorSpace;
        sci.imageExtent = extent;
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        // Android's compositor turns the picture to the screen (an identity
        // pre-transform): the game doesn't draw it rotated, and with the
        // surface's own currentTransform (a phone's 90 degrees in landscape)
        // it was shown sideways and stretched. The desktops' is identity.
        sci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                               : caps.currentTransform;
        // A pre-transform other than the surface's own makes Android answer every acquire and
        // present with VK_SUBOPTIMAL_KHR: it is what is wanted, so that answer asks for no
        // rebuild (each one waits for the GPU: three hitches after every rotation or resume).
        if (sci.preTransform != caps.currentTransform) suboptimal_rebuilds = 3;
        // Android gives a turned surface's size as the screen's own (a phone's
        // portrait) way round: drawn unturned, the images are the window's way
        // round (landscape), or the compositor squeezes a portrait picture into
        // the landscape window. Which way the window is decides, so a system that
        // already gives it turned is left as it is.
        constexpr VkSurfaceTransformFlagsKHR kTurned = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR |
                                                       VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR |
                                                       VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR;
        if (sci.preTransform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR && (caps.currentTransform & kTurned) &&
            (w > h) != (extent.width > extent.height) && extent.height <= caps.maxImageExtent.width &&
            extent.width <= caps.maxImageExtent.height)
            std::swap(extent.width, extent.height), sci.imageExtent = extent;
        // Opaque, where the surface has it (not every one does: some Android ones only inherit).
        sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
            for (VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                                  VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
                if (caps.supportedCompositeAlpha & a) {
                    sci.compositeAlpha = a;
                    break;
                }
        sci.presentMode = mode;
        sci.clipped = VK_TRUE;
        sci.oldSwapchain = swapchain;
        // The old images are let go once our last picture into them is drawn (its fence) and every present of
        // them is over (theirs). Without those fences only the whole device at rest says so, which waits for
        // the game's next frame as well: at every step of a window being dragged larger.
        const bool fenced = present_fences && cmd;
        if (fenced) wait_fence(gpu.device, done, "the picture on its way to the window");
        else check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle before swapchain recreation");
        VkSwapchainKHR next = VK_NULL_HANDLE;
        const VkResult made = refuse_swapchains > 0 ? (--refuse_swapchains, VK_ERROR_OUT_OF_DEVICE_MEMORY)
                                                    : vkCreateSwapchainKHR(gpu.device, &sci, nullptr, &next);
        if (!wait_all_presented() && fenced) check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle before swapchain recreation");
        // oldSwapchain is retired even when vkCreateSwapchainKHR fails.
        destroy_views();
        if (swapchain) vkDestroySwapchainKHR(gpu.device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
        waitable_id = 0;
        // Some drivers refuse one while the screen changes mode or another program holds it full screen, or
        // for want of memory for a larger window's images. The old one is retired all the same: this picture
        // isn't shown, and the next asks again, for ten seconds of refusals.
        if (made == VK_ERROR_INITIALIZATION_FAILED || made == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR || made == VK_ERROR_OUT_OF_HOST_MEMORY ||
            made == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
            rebuild_why = result_name(made);
            if (swapchain_refused.failed(std::chrono::steady_clock::now()) > std::chrono::seconds(10)) check(made, "vkCreateSwapchainKHR");
#if defined(QILIN_ANDROID)
            // (There it is the window itself that is gone: a surface for the new one.)
            if (made == VK_ERROR_INITIALIZATION_FAILED || made == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) recreate_surface();
#endif
            return false;
        }
        if (!surface_ready(made, "vkCreateSwapchainKHR")) return false;
        swapchain_refused.worked();
        swapchain = next;
        mode_now = mode;
        switchable = std::move(kept);
        if (!surface_ready(vkGetSwapchainImagesKHR(gpu.device, swapchain, &n, nullptr), "vkGetSwapchainImagesKHR")) return false;
        if (!n) return false;
        swap_images.resize(n);
        if (!surface_ready(vkGetSwapchainImagesKHR(gpu.device, swapchain, &n, swap_images.data()), "vkGetSwapchainImagesKHR")) return false;
        if (!n) return false;
        swap_images.resize(n);
        for (VkImage im : swap_images) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = im;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = swap_format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView v;
            check(vkCreateImageView(gpu.device, &vci, nullptr, &v), "vkCreateImageView");
            swap_views.push_back(v);
        }
        for (VkSemaphore s : rendered) vkDestroySemaphore(gpu.device, s, nullptr);
        rendered.resize(n);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto& s : rendered) check(vkCreateSemaphore(gpu.device, &si, nullptr, &s), "vkCreateSemaphore");
        make_present_fences(n);
        set_format(looks, swap_format);
        acquire_stuck = false;
        need_rebuild = check_size = false;
        static int described = 0;  // (for a report: the first few)
        if (described < 4)
            ++described, note("display: the window has %u images of %ux%u, format %d, %s, present mode %d, transform %#x of %#x", n, extent.width, extent.height,
                              static_cast<int>(swap_format), gpu.present_fences ? "presents fenced" : "presents unfenced", static_cast<int>(mode_now),
                              static_cast<unsigned>(sci.preTransform), static_cast<unsigned>(caps.currentTransform));
        if (had.width == extent.width && had.height == extent.height)
            if (const std::string said = watch.made_again(std::chrono::steady_clock::now(), rebuild_why); !said.empty()) note("display: %s", said.c_str());
        rebuild_why = "it was asked for";
        return true;
    }

    // The picture's place in a target this size: see Scaling.
    VkRect2D place(VkExtent2D size, float aspect, uint32_t lines) const {
        if (picture.scaling == Scaling::stretch) return {{0, 0}, size};
        const auto r = picture_viewport(size.width, size.height, aspect, picture.scaling == Scaling::integer ? lines : 0);
        return {{static_cast<int32_t>(r.x), static_cast<int32_t>(r.y)}, {r.w, r.h}};
    }

    // Before a frame's commands, with nothing in flight: the passes before the
    // look made ready for this picture and size, and the look's source set.
    void prepare(VkImageView view, uint32_t sw, uint32_t sh, VkExtent2D size, VkRect2D r, Looks& into, bool unchanged = false) {
        // FSR where the picture is shown larger than it is: at whole multiples its pixels are the point.
        const bool fsr = picture.fsr && picture.scaling != Scaling::integer;
        const bool use_crt = picture.look == Look::crt;
        const Post::Result shown = post.prepare(view, sw, sh, picture.smaa, fsr, r.extent.width, r.extent.height, picture.sharpness,
                                                use_crt ? VK_FORMAT_UNDEFINED : into.format, unchanged, colours);
        look = VK_NULL_HANDLE;
        bars = picture.soft_bars && (r.extent.width < size.width || r.extent.height < size.height) ? look_pipeline(into, kBars) : VK_NULL_HANDLE;
        if (shown.draws) {
            if (bars) give_source(view, linear);  // (the bars alone: the picture as it came)
            return;
        }
        // (No window pixel holds more than one of the picture's: nothing for the plain look's area filter.)
        const bool enlarged = r.extent.width >= shown.width && r.extent.height >= shown.height;
        look = look_pipeline(into, use_crt ? kCrt : enlarged ? kFlat : kPlain);
        give_source(shown.view, picture.smooth || picture.look == Look::crt ? linear : nearest);
    }
    void give_source(VkImageView view, VkSampler sampler) {
        VkDescriptorImageInfo ii{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr.pImageInfo = &ii;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
    }

    // Record: the source ready to sample (uploading the frame if it's ours),
    // the passes on it, then the drawing into dst, left in final_layout.
    void record(VkImage dst, VkImageView dst_view, VkExtent2D dst_size, VkRect2D r, VkImageLayout final_layout, float aspect, uint32_t lines,
                VkImage src, bool with_overlay) {
        constexpr VkPipelineStageFlags2 kDrawn = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        // What may have made the picture, and what uses it after (the renderer's passes and copies).
        constexpr VkPipelineStageFlags2 kUsers = kDrawn | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                                 VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        const VkPipelineStageFlags2 reads_at = post.reads_at() | (bars ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VkPipelineStageFlags2{0});
        // One barrier command before each pass and one at the end, each with every change due by then, between
        // the stages that need it: the next frame's vertices, which a tiled GPU could be working on
        // while this picture's pixels are drawn, aren't held back.
        ImageBarriers barriers;
        stamps.begin(cmd);
        post.set_stamps(stamps.on() ? &stamps : nullptr);
        if (src == VK_NULL_HANDLE) {
            transition(cmd, frame.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {frame.width, frame.height, 1};
            vkCmdCopyBufferToImage(cmd, staging.buffer, frame.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            barriers.add(frame.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                         reads_at);
        } else {  // drawn by the caller: wait for it
            barriers.add(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kUsers, reads_at);
        }
        post.record(cmd, barriers);
        barriers.add(dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kDrawn, kDrawn);  // (after the wait for the image, at kDrawn)
        barriers.flush(cmd);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = dst_view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        const bool fills_target = r.offset.x == 0 && r.offset.y == 0 && r.extent.width == dst_size.width && r.extent.height == dst_size.height;
        color.loadOp = fills_target ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, dst_size};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        const VkViewport vp{float(r.offset.x), float(r.offset.y), float(r.extent.width), float(r.extent.height), 0, 1};
        const VkRect2D whole{{0, 0}, dst_size};
        const auto draw_with = [&](VkPipeline pipeline, const VkViewport& at, const VkRect2D& within) {
            vkCmdSetViewport(cmd, 0, 1, &at);
            vkCmdSetScissor(cmd, 0, 1, &within);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
            // (Every look's shader names the push constants, so every one is given them: VUID-vkCmdDraw-None-08601.)
            Push p{{lines ? static_cast<float>(std::clamp(rounded_raster_width(lines, aspect), 1.0, double{UINT32_MAX})) : vp.width,
                          lines ? float(lines) : vp.height}, picture.scanlines, picture.mask, {}, colours.power};
            for (size_t i = 0; i < 3; ++i) std::copy(colours.rows[i].begin(), colours.rows[i].end(), p.rows[i]);
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        };
        if (bars) {  // the window's bare parts, each on its own: under the picture nothing is drawn twice
            const VkViewport full{0, 0, float(dst_size.width), float(dst_size.height), 0, 1};
            const auto left = uint32_t(r.offset.x), top = uint32_t(r.offset.y), right = left + r.extent.width, bottom = top + r.extent.height;
            const VkRect2D bare[] = {{{0, 0}, {left, dst_size.height}},
                                     {{int32_t(right), 0}, {dst_size.width - right, dst_size.height}},
                                     {{int32_t(left), 0}, {r.extent.width, top}},
                                     {{int32_t(left), int32_t(bottom)}, {r.extent.width, dst_size.height - bottom}}};
            for (const VkRect2D& b : bare)
                if (b.extent.width && b.extent.height) draw_with(bars, full, b);
        }
        if (look) draw_with(look, vp, whole);
        else post.draw(cmd, r);
        if (overlay && with_overlay) {
            const VkViewport full{0, 0, float(dst_size.width), float(dst_size.height), 0, 1};
            vkCmdSetViewport(cmd, 0, 1, &full);
            vkCmdSetScissor(cmd, 0, 1, &whole);
            overlay(cmd);
        }
        vkCmdEndRendering(cmd);
        stamps.at(cmd, look ? "the picture" : "the last pass");
        // (To the display, the submission's semaphore makes the wait; else a copy reads it.)
        barriers.add(dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, final_layout, kDrawn,
                     final_layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
        if (src != VK_NULL_HANDLE)  // back as the caller gave it
            barriers.add(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kUsers);
        barriers.flush(cmd);
    }
};

VkSurfaceFormatKHR choose_surface_format(const std::vector<VkSurfaceFormatKHR>& formats) {
    const auto rank = [](const VkSurfaceFormatKHR& f) {
        if (f.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return 0;
        switch (f.format) {
            case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_R8G8B8A8_UNORM: return 4;
            case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
            case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return 3;
            case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return 1;  // (pale)
            default: return 2;
        }
    };
    VkSurfaceFormatKHR chosen{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    int best = -1;
    for (const VkSurfaceFormatKHR& f : formats)
        if (const int r = rank(f); r > best || (r == best && r == 4)) chosen = f, best = r;  // (8-bit: the last listed, as before)
    return chosen;
}

VkPresentModeKHR present_mode(const std::vector<VkPresentModeKHR>& modes, bool vsync, bool variable_refresh) {
    const auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    if (vsync) return VK_PRESENT_MODE_FIFO_KHR;  // (every driver has it; a variable-refresh display follows it)
    // Off on a variable-refresh display: immediate, which keeps the display following each picture
    // (mailbox turns that off on the desktop drivers, the display back at its fixed rate and frames
    // shown unevenly). Otherwise mailbox, which doesn't tear, else immediate.
    if (variable_refresh && has(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
    if (has(VK_PRESENT_MODE_MAILBOX_KHR)) return VK_PRESENT_MODE_MAILBOX_KHR;
    if (has(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
    return VK_PRESENT_MODE_FIFO_KHR;
}

WindowSize fit_window(uint32_t width, uint32_t height, int free_w, int free_h, double share) {
    if (free_w <= 0 || free_h <= 0 || !width || !height) return {width, height};
    const double fit = std::min({1.0, share * free_w / double(width), share * free_h / double(height)});
    if (fit >= 1.0) return {width, height};
    return {uint32_t(std::max(320.0, std::floor(width * fit))), uint32_t(std::max(240.0, std::floor(height * fit)))};
}

SurfaceTries::Next SurfaceTries::lost(std::chrono::steady_clock::time_point now) {
    // Seconds since the last: the window was minimised or the computer slept in between, which isn't
    // time spent trying.
    if (count_ && now - last_ > std::chrono::seconds(5)) count_ = 0;
    last_ = now;
    if (!count_++) since_ = now;
    if (count_ <= 5) return Next::again;
    return now - since_ > std::chrono::seconds(30) ? Next::give_up : Next::wait;
}

// The lines for this system of a list of layouts that SDL can't read as it lies there, because an editor put a mark in
// front of it (Windows' Notepad: "Unicode" is UTF-16, "UTF-8 with BOM" hides the first line). Empty if there is no mark.
std::string controller_db_text(std::string_view file) {
    std::string all;
    if (file.starts_with("\xEF\xBB\xBF")) {
        all = file.substr(3);
    } else if (file.starts_with("\xFF\xFE") || file.starts_with("\xFE\xFF")) {
        char* const text = SDL_iconv_string("UTF-8", file[0] == '\xFF' ? "UTF-16LE" : "UTF-16BE", file.data() + 2, (file.size() - 2) & ~size_t{1});
        if (text) all = text;
        SDL_free(text);
    }
    // (Given as text, SDL would take the other systems' lines as well.)
    std::string out;
    // (As SDL compares them: in small letters or large, and the Mac by the name it had in SDL 2, which the lists still use.)
    const auto here = [](std::string_view line) {
        const size_t at = line.find("platform:");
        if (at == line.npos) return true;
        const std::string_view rest = line.substr(at + 9), name = rest.substr(0, rest.find(','));
        const auto is = [name](std::string_view system) { return name.size() == system.size() && SDL_strncasecmp(name.data(), system.data(), name.size()) == 0; };
        const std::string_view system = SDL_GetPlatform();
        return is(system) || (system == "macOS" && is("Mac OS X"));
    };
    for (size_t at = 0; at < all.size();) {
        const size_t end = std::min(all.find('\n', at), all.size());
        std::string line = all.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line.back() != ',') line += ',';
        if (here(line)) out += line + "\n";
    }
    return out;
}

bool use_controller_db(const char* folder) {
    if (!folder) return false;
    const std::string path = std::string(folder) + "gamecontrollerdb.txt";
    SDL_PathInfo info{};
    if (!SDL_GetPathInfo(path.c_str(), &info) || info.type != SDL_PATHTYPE_FILE) return false;
    if (SDL_getenv("SDL_GAMECONTROLLERCONFIG_FILE")) return true;  // (the environment's, which SDL reads itself)
    if (size_t size = 0; info.size <= 16u << 20) {
        if (void* const file = SDL_LoadFile(path.c_str(), &size)) {
            std::string text = controller_db_text({static_cast<const char*>(file), size});
            SDL_free(file);
            if (!text.empty()) {  // (behind what is set already, by Steam for one)
                if (const char* set = SDL_GetHint(SDL_HINT_GAMECONTROLLERCONFIG); set && *set) text = std::string(set) + "\n" + text;
                if (!SDL_SetHintWithPriority(SDL_HINT_GAMECONTROLLERCONFIG, text.c_str(), SDL_HINT_OVERRIDE)) return false;
                say("controllers: layouts from %s too", path.c_str());
                return true;
            }
        }
    }
    if (!SDL_SetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE, path.c_str())) return false;
    say("controllers: layouts from %s too", path.c_str());
    return true;
}

std::string controller_key(const std::string& family, const char* path, const std::vector<std::string>& open,
                           const std::map<std::string, std::string>& last_paths) {
    const auto unused = [&](const std::string& key) { return std::find(open.begin(), open.end(), key) == open.end(); };
    const auto key_family = [](std::string_view key) -> std::string_view {
        const auto split = key.rfind(':');
        if (split == key.npos) return {};
        const auto index = key.substr(split + 1);
        if (index.empty() || index.find_first_not_of("0123456789") != index.npos) return {};
        return key.substr(0, split);
    };
    const auto model_end = family.find(':');
    const auto model = std::string_view(family).substr(0, model_end == family.npos ? 0 : model_end + 1);
    const auto identity = std::string_view(family).substr(model.size());
    const auto anonymous = [&](std::string_view identifier) {
        return identifier.starts_with("n:") || (model == "wii:" && identifier.starts_with("p:"));
    };
    const bool known_serial = identity.starts_with("s:");
    const std::string* remembered = nullptr;
    unsigned remembered_count = 0;
    for (const auto& [key, last] : last_paths) {
        if (key_family(key) == family) {
            remembered = &key;
            ++remembered_count;
        }
    }
    if (path && *path) {
        const auto same_path = [path](std::string_view last) {
#if defined(_WIN32)
            // SDL's Windows HID paths can vary in ASCII case. Preserve case on POSIX.
            const std::string_view current(path);
            const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            return std::equal(last.begin(), last.end(), current.begin(), current.end(),
                              [&](char a, char b) { return lower(a) == lower(b); });
#else
            return last == path;
#endif
        };
        const auto other_serial = [&](const auto& entry) {
            const auto saved = key_family(entry.first);
            return saved != family && saved.starts_with(model) && saved.substr(model.size()).starts_with("s:") &&
                   same_path(entry.second);
        };
        const bool allow_compatible = !model.empty() &&
            (!known_serial || !std::any_of(last_paths.begin(), last_paths.end(), other_serial));
        const std::string* match = nullptr;
        unsigned best_rank = 0;
        unsigned matches = 0;
        for (const auto& [key, last] : last_paths) {
            const auto saved = key_family(key);
            if (saved.empty() || !same_path(last)) continue;
            unsigned rank = 0;
            if (saved == family) {
                rank = last == path ? 3 : 2;
            } else if (allow_compatible && saved.starts_with(model) &&
                       (anonymous(identity) || anonymous(saved.substr(model.size())))) {
                rank = 1;
            }
            if (rank == 0 || rank < best_rank) continue;
            if (rank > best_rank) {
                best_rank = rank;
                matches = 0;
            }
            match = &key;
            ++matches;
        }
        // Equal matches cannot identify a device. An occupied match also
        // cannot be reassigned to a different controller on the same path.
        if (matches == 1 && unused(*match)) return *match;
    }

    // The only remembered controller of its family keeps its key on a new port or Bluetooth path, even
    // if its saved slot number is not zero: a player's chosen controller still matches. With a serial that
    // is the same device; without one it is, unless a twin arrives first while the remembered one is away,
    // and then the two keep their own numbers (and paths) from the next time on.
    if (remembered_count == 1 && unused(*remembered)) return *remembered;

    // Unknown paths among several remembered twins, and duplicate serials, get an unreserved key.
    const bool reserve_paths = anonymous(identity) || remembered_count > 1;
    const std::string numbered = family + ":";
    for (unsigned index = 0;; ++index) {
        std::string key = numbered + std::to_string(index);
        if (unused(key) && (!reserve_paths || !last_paths.contains(key))) return key;
    }
}

Display::Display(const Options& options) : impl_(std::make_unique<Impl>()) {
#if defined(QILIN_ANDROID)
    // The whole screen, always. Without SDL's full screen the phone's status and navigation bars lay over the game (a
    // player of Ridge Racer 7), and the menu has no switch for it there.
    const bool full_screen = true;
#else
    [[maybe_unused]] const bool full_screen = options.fullscreen || (steam_game_mode() && !options.never_shown);
#endif
    Impl& d = *impl_;
    d.options = options;
    set_picture(options.picture);
    if (options.headless) {
        d.make_device();
    } else {
#if !defined(QILIN_IOS)
        Gpu::start_early();
#endif
        // Controllers work whichever window has the focus (the game is often
        // started from a console, which may keep it).
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        // What the system's sound mixer and the like call the game (before the sound starts: it
        // comes after the display), as Punch-Out!!'s and Billy Hatcher's: else "SDL Application".
        SDL_SetHint(SDL_HINT_APP_NAME, options.title);
        // SDL asks Windows for a clock tick of a millisecond, for sleeps that are made with precise timers.
        if (has_precise_timers()) SDL_SetHint(SDL_HINT_TIMER_RESOLUTION, "0");
        use_controller_db(SDL_GetBasePath());
        // What SDL has to say (a controller it can't open, a driver that fails) went to a console nobody sees: into
        // the log, a line that comes again and again once.
        SDL_SetLogOutputFunction([](void*, int, SDL_LogPriority priority, const char* message) {
            static std::mutex lock;
            static std::string last;
            if (priority < SDL_LOG_PRIORITY_WARN || !message) return;
            {
                const std::lock_guard hold(lock);
                if (last == message) return;
                last = message;
            }
            note("SDL: %s", message);
        }, nullptr);
#if defined(__APPLE__) && !defined(QILIN_IOS)
        keep_from_napping();
#endif
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) die("SDL can't start: %s", SDL_GetError());
        d.log_input = std::getenv("MKDD_INPUT_LOG") != nullptr;
        list_controllers();
        d.last_paths = load_controller_paths(options.controller_history);
        d.open_all_pads();  // those already connected (not only the ones SDL announces later)
        const SDL_DisplayID on = display_named(options.monitor);
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, options.title);
        // Where it was last left, if a display still shows that corner, and
        // the monitor setting doesn't name another display; else centred on the display.
        SDL_DisplayID home = on;
        bool placed = false;
        if (options.x != Options::kCentered && options.y != Options::kCentered) {
            const SDL_Point corner{options.x, options.y};
            const SDL_DisplayID at = SDL_GetDisplayForPoint(&corner);
            placed = at != 0 && (options.monitor.empty() || at == on);
            if (placed) home = at;
        }
        // At its size, or smaller where the display can't hold it (a 1366x768 laptop at 125%, whose
        // desktop is 1093x614 in the window's units), its shape kept: nine tenths of what is free (less
        // the taskbar or the menu bar) at most; a size the player left, all of it.
        SDL_Rect free_area{};
        if (!SDL_GetDisplayUsableBounds(home, &free_area)) free_area = {};
        const WindowSize size = fit_window(options.width, options.height, free_area.w, free_area.h, options.size_kept ? 1.0 : 0.9);
        const int centered = int(SDL_WINDOWPOS_CENTERED_DISPLAY(on));
        const auto position = placed
            ? keep_window_on_display({options.x, options.y}, free_area.x, free_area.y, free_area.w, free_area.h, size.width, size.height)
            : WindowPosition{centered, centered};
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, size.width);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, size.height);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, position.x);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, position.y);
#if defined(QILIN_IOS)
        // The whole screen, always (the status bar hidden with it), its
        // surface from a Metal layer (make_sdl_surface).
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_METAL_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
#else
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, options.never_shown);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, full_screen);
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_MAXIMIZED_BOOLEAN, options.maximized && !full_screen);
#endif
        d.window = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
        if (!d.window) die("can't open a window: %s", SDL_GetError());
        d.loop_thread = std::this_thread::get_id();
        d.app_watched = SDL_AddEventWatch(Impl::app_event_watch, &d);
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        // No smaller than half the console's picture: a window dragged down to a few pixels left the
        // settings menu unusable in it and the picture nothing to see.
        SDL_SetWindowMinimumSize(d.window, 320, 240);
#endif
        d.cursor_activity_at = SDL_GetTicks();
        d.input_at = SDL_GetTicksNS();
        d.make_device();
    }
    if (d.window && full_screen) set_fullscreen(true);  // created borderless: now the mode that shows frames evenly
}

Display::~Display() {
    Impl& d = *impl_;
    if (d.app_watched) SDL_RemoveEventWatch(Impl::app_event_watch, &d);
    d.drop_device(false);
    while (!d.pads.empty()) d.close_pad(d.pads.back().id, false);
    if (d.window) {
        if (d.live_watch) SDL_RemoveEventWatch(d.live_watch, &d);
        d.show_idle_cursor(false);
        SDL_DestroyWindow(d.window);
        // Only what this display started: SDL_Quit would also end the sound
        // output's audio subsystem, which it owns and quits itself.
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    }
}

bool Display::poll() {
    Impl& d = *impl_;
    if (!d.window) return true;
    d.menu_pad_buttons = 0;
    for (Impl::Pad& pad : d.pads) pad.menu_tapped = pad.menu_buttons = 0;
    d.menu_mouse_buttons = 0;
    d.tapped_keys.fill(false);
    SDL_MouseButtonFlags mouse_pressed = 0;
    const SDL_WindowID window_id = SDL_GetWindowID(d.window);
    bool accepts_keys = focused();
    SDL_Event e;
    bool accepts_presses = accepts_keys;
    const auto clear_taps = [](Impl::Pad& pad) {
        pad.tapped = pad.trigger_tap_l = pad.trigger_tap_r = 0;
        pad.first_press = Impl::Pad::kNoPress;
    };
    for (Impl::Pad& pad : d.pads) {
        clear_taps(pad);
        pad.join_gate_at_poll_start = pad.join_blocked != 0;
    }
    size_t next_press = 0;
    const auto note_press = [&](Impl::Pad& pad) {
        if (!pad.pressed && !pad.join_blocked && pad.first_press == Impl::Pad::kNoPress) pad.first_press = next_press++;
    };
    const auto clear_focus_input = [&] {
        for (Impl::Pad& pad : d.pads) clear_taps(pad);
        d.buttons = 0;
        for (Impl::Pad& pad : d.pads) pad.analog_held = 0, pad.state = PadState{true, 0, 0, 0, 0, 0, 0, 0};
        rumble_off();
    };
    bool refresh_pads = false;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND ||
            (e.type == SDL_EVENT_WINDOW_FOCUS_LOST && e.window.windowID == window_id)) {
            d.tapped_keys.fill(false);
            d.menu_mouse_buttons = 0;
            mouse_pressed = 0;
            for (Impl::Pad& pad : d.pads) pad.menu_tapped = 0;
            accepts_keys = false;
        }
        if (!accepts_event(e, window_id)) continue;
        if (by_player(e)) d.input_at = SDL_GetTicksNS();
        if ((e.type == SDL_EVENT_MOUSE_MOTION && (e.motion.xrel != 0 || e.motion.yrel != 0)) ||
            e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP ||
            e.type == SDL_EVENT_MOUSE_WHEEL || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
            e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
            d.cursor_activity();
        // No present may have been attempted during the visibility gap.
        // Reset here even if hide and show are delivered in the same poll.
        if (e.type == SDL_EVENT_WINDOW_HIDDEN || e.type == SDL_EVENT_WINDOW_SHOWN ||
            e.type == SDL_EVENT_WINDOW_MINIMIZED || e.type == SDL_EVENT_WINDOW_RESTORED ||
            e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
            d.counting = false;
            d.hidden_next = {};
        }
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
            refresh_pads = true;
        // Clear input even when focus returns before this poll drains the queue.
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND)
            accepts_presses = false;
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) clear_focus_input();
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return false;
        const bool fullscreen_event = e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN;
        const bool display_event = e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED || e.type == SDL_EVENT_DISPLAY_ORIENTATION;
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED || e.type == SDL_EVENT_WINDOW_RESTORED)
            d.check_size = true, d.suboptimal_rebuilds = 0;
        if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || fullscreen_event ||
            (display_event && e.display.displayID == SDL_GetDisplayForWindow(d.window))) {
            d.need_rebuild = true, d.suboptimal_rebuilds = 0;
            d.forget_surface();
            d.reset_vblank_clock();
        }
        if (fullscreen_event && !steam_game_mode()) d.fullscreen_changed = true;  // (there it isn't the player's choice, to be kept)
        // Full screen taken to another monitor (Windows+Shift+arrow, the first one unplugged): the mode that shows
        // frames evenly is each monitor's own.
        if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED && fullscreen() && !d.options.never_shown) {
            const SDL_DisplayID now = SDL_GetDisplayForWindow(d.window);
            if (now && now != d.fullscreen_display) fullscreen_on(true, now);
        }
        // The app out of the front, and in it again (app_event_watch has seen to the picture): the controls are let go.
        if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND) {
            clear_focus_input();
        }
        if (e.type == SDL_EVENT_JOYSTICK_ADDED && !SDL_IsGamepad(e.jdevice.which)) {
            d.close_disconnected_pads();
            if (d.map_wheel(e.jdevice.which)) d.open_pad(e.jdevice.which);  // a steering wheel: a pad now
            else list_controllers();  // say why it isn't used
        }
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
            accepts_keys = accepts_presses = !d.background;
        if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND)
            accepts_keys = accepts_presses = focused();  // the background flag has been updated
        if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMAPPED) {
            // Free stale identities before a reconnected controller gets its key.
            d.close_disconnected_pads();
            if (e.type == SDL_EVENT_GAMEPAD_REMAPPED) {
                for (Impl::Pad& pad : d.pads) {
                    if (pad.id != e.gdevice.which) continue;
                    // Buffered presses and hysteresis belong to the old mapping.
                    pad.remap_needs_release |= (pad.consumed_buttons | pad.consumed_axes) != 0;
                    pad.consumed_buttons = pad.consumed_axes = pad.menu_tapped = 0;
                    clear_taps(pad);
                    pad.analog_held = 0;
                    // The old mapping's physical bits cannot describe the new one.
                    pad.remap_needs_release |= pad.join_blocked != 0;
                    pad.join_blocked = 0;
                    pad.faces = pad_faces(pad.pad);  // the letters may have changed with the mapping
                    ++pad.mapping_revision;
                    break;
                }
            }
            d.open_pad(e.gdevice.which);
        }
        if (e.type == SDL_EVENT_GAMEPAD_REMOVED) d.close_pad(e.gdevice.which);
        const bool local_key = (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) &&
            e.key.windowID == window_id && e.key.scancode > SDL_SCANCODE_UNKNOWN && e.key.scancode < SDL_SCANCODE_COUNT;
        // A non-repeating down starts a new press even if focus changes hid
        // the preceding release. Repeats keep the original press's owner.
        if (local_key && (e.type == SDL_EVENT_KEY_UP || !e.key.repeat))
            d.consumed_keys[e.key.scancode] = false;
        // SDL's window flags can already reflect a later focus-gained event.
        // Use the state at this point in the queue for shortcuts and menu input.
        if (!accepts_keys && requires_focus(e)) continue;
        // Full screen, whatever else is going on.
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
            (e.key.key == SDLK_F11 || ((e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && (e.key.mod & SDL_KMOD_ALT)))) {
            if (local_key) d.consumed_keys[e.key.scancode] = true;
            set_fullscreen(!fullscreen());
            continue;
        }
        const SDL_MouseButtonFlags mouse_button = [&] {
            if ((e.type != SDL_EVENT_MOUSE_BUTTON_DOWN && e.type != SDL_EVENT_MOUSE_BUTTON_UP) ||
                e.button.windowID != window_id) return SDL_MouseButtonFlags{0};
            switch (e.button.button) {
            case SDL_BUTTON_LEFT: return SDL_BUTTON_LMASK;
            case SDL_BUTTON_RIGHT: return SDL_BUTTON_RMASK;
            case SDL_BUTTON_MIDDLE: return SDL_BUTTON_MMASK;
            default: return SDL_MouseButtonFlags{0};
            }
        }();
        // A press starts fresh, and a release clears any menu ownership.
        d.consumed_mouse &= ~mouse_button;
        if (e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE && e.window.windowID == window_id)
            d.menu_mouse_buttons = 0;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && accepts_keys) d.menu_mouse_buttons |= mouse_button;
        const bool handled = d.hook && d.hook(&e);
        const bool axis_motion = e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION;
        const bool trigger_motion = axis_motion &&
            (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        const uint32_t stick_tap = axis_motion ? stick_direction(e.gaxis.axis, e.gaxis.value, d.stick_threshold) : 0;
        const uint32_t trigger_bit = trigger_motion
            ? uint32_t(e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? kPadLT : kPadRT) : 0u;
        if (axis_motion && accepts_presses && (trigger_motion || e.gaxis.axis < kStickButtons.size())) {
            const auto pad = std::find_if(d.pads.begin(), d.pads.end(), [&](const Impl::Pad& item) { return item.id == e.gaxis.which; });
            if (pad != d.pads.end()) {
                const auto sides = trigger_motion ? StickButtons{trigger_bit, trigger_bit} : kStickButtons[e.gaxis.axis];
                const uint32_t direction = e.gaxis.value < 0 ? sides.negative : sides.positive;
                const uint32_t axis = sides.negative | sides.positive;
                const int amplitude = trigger_motion ? e.gaxis.value : std::abs(int(e.gaxis.value));
                const unsigned threshold = trigger_motion ? d.trigger_threshold : d.stick_threshold;
                pad->join_blocked &= ~axis | (axis_pressed(amplitude, threshold, true) ? direction : 0);
                // As for a menu-owned button, hold ownership until physical release.
                if ((pad->consumed_axes & axis) != direction || !axis_pressed(amplitude, threshold, true))
                    pad->consumed_axes &= ~axis;
                if (axis_pressed(amplitude, threshold, false)) {
                    note_press(*pad);
                    if (handled) {
                        pad->consumed_axes |= direction;
                        pad->menu_tapped |= direction;
                    }
                }
            }
        }
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            for (Impl::Pad& pad : d.pads) {
                if (pad.id != e.gbutton.which) continue;
                // By the same per-pad bits as the taps and the held buttons below.
                if (const uint32_t bit = bit_for(pad.faces, static_cast<SDL_GamepadButton>(e.gbutton.button))) {
                    pad.consumed_buttons &= ~bit;
                    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) pad.join_blocked &= ~bit;
                    if (accepts_presses && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) note_press(pad);
                    if (handled && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                        pad.consumed_buttons |= bit;
                        if (accepts_keys) pad.menu_tapped |= bit;
                    }
                }
                break;
            }
        }
        if (handled) {
            if (local_key && e.type == SDL_EVENT_KEY_DOWN) d.consumed_keys[e.key.scancode] = true;
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) d.consumed_mouse |= mouse_button;
            continue;
        }
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && accepts_keys) mouse_pressed |= mouse_button;
        if (e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE && e.window.windowID == window_id) mouse_pressed = 0;
        // SDL's held state is already up for a press and release in this poll.
        if (local_key && e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && accepts_keys)
            d.tapped_keys[e.key.scancode] = true;
        const bool button_down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (accepts_presses && (button_down || trigger_motion || stick_tap)) {
            const SDL_JoystickID id = button_down ? e.gbutton.which : e.gaxis.which;
            const auto pad = std::find_if(d.pads.begin(), d.pads.end(), [id](const Impl::Pad& item) { return item.id == id; });
            if (pad != d.pads.end()) {
                if (button_down) {
                    pad->tapped |= bit_for(pad->faces, static_cast<SDL_GamepadButton>(e.gbutton.button));
                } else if (stick_tap) {
                    pad->tapped |= stick_tap & ~pad->consumed_axes;
                } else if (!(pad->consumed_axes & trigger_bit)) {
                    int& peak = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? pad->trigger_tap_l : pad->trigger_tap_r;
                    peak = std::max(peak, static_cast<int>(e.gaxis.value));
                }
            }
        }
    }
    d.update_idle_cursor(focused());
    int key_count = 0;
    const bool* held_keys = SDL_GetKeyboardState(&key_count);
    const int available = held_keys ? std::clamp(key_count, 0, int(SDL_SCANCODE_COUNT)) : 0;
    for (int i = 0; i < available; ++i)
        d.game_keys[i] = d.tapped_keys[i] || (held_keys[i] && !d.consumed_keys[i]);
    std::copy(d.tapped_keys.begin() + available, d.tapped_keys.end(), d.game_keys.begin() + available);
    d.refresh_gamepads(refresh_pads);
    d.rest_screen();
    if (!focused()) {
        clear_focus_input();
        return true;
    }
    uint32_t b = 0;
    std::vector<std::pair<Impl::Pad*, uint32_t>> joining;
    for (Impl::Pad& pad : d.pads) {
        SDL_Gamepad* p = pad.pad;
        uint32_t held = pad.tapped;
        uint32_t physical_buttons = 0;
        for (const auto& m : kGamepadButtons)
            if (SDL_GetGamepadButton(p, m.sdl)) physical_buttons |= bit_for(pad.faces, m.sdl);
        pad.consumed_buttons &= physical_buttons;
        held |= physical_buttons & ~pad.consumed_buttons;
        uint32_t analog = 0;
        const auto axis_button = [&](int value, unsigned threshold, uint32_t bit) {
            if (axis_pressed(value, threshold, ((pad.analog_held | pad.tapped | pad.consumed_axes) & bit) != 0)) analog |= bit;
        };
        const int trigger_l = sampled_trigger(SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFT_TRIGGER),
                                              pad.trigger_tap_l, d.trigger_threshold);
        const int trigger_r = sampled_trigger(SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER),
                                              pad.trigger_tap_r, d.trigger_threshold);
        axis_button(trigger_l, d.trigger_threshold, kPadLT);
        axis_button(trigger_r, d.trigger_threshold, kPadRT);
        // Each stick's directions as buttons too (SDL's y runs down).
        const int lx = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTX), ly = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTY);
        const int rx = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTX), ry = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_RIGHTY);
        const std::array sticks{lx, ly, rx, ry};
        for (std::size_t axis = 0; axis < sticks.size(); ++axis) {
            axis_button(-sticks[axis], d.stick_threshold, kStickButtons[axis].negative);
            axis_button(sticks[axis], d.stick_threshold, kStickButtons[axis].positive);
        }
        pad.analog_held = analog;
        pad.consumed_axes &= analog;
        pad.menu_buttons = pad.menu_tapped | pad.consumed_buttons | pad.consumed_axes;
        held = (held | analog) & ~pad.consumed_axes;
        const auto gameplay_axis = [&](int value, uint32_t directions) {
            return pad.remap_needs_release || (pad.consumed_axes & directions) ? 0 : value;
        };
        if (pad.remap_needs_release && (held | pad.menu_buttons) == 0) pad.remap_needs_release = false;
        if (pad.remap_needs_release) {
            pad.menu_buttons |= held;
            held = 0;
        }
        d.menu_pad_buttons |= pad.menu_buttons;
        const auto unit = [](int v) { return std::clamp(float(v) / 32767.0f, -1.0f, 1.0f); };
        pad.state.connected = true;
        pad.state.buttons = held;
        pad.state.lx = unit(gameplay_axis(lx, kPadLSLeft | kPadLSRight));
        pad.state.ly = -unit(gameplay_axis(ly, kPadLSUp | kPadLSDown));
        pad.state.rx = unit(gameplay_axis(rx, kPadRSLeft | kPadRSRight));
        pad.state.ry = -unit(gameplay_axis(ry, kPadRSUp | kPadRSDown));
        pad.state.lt = std::max(unit(gameplay_axis(trigger_l, kPadLT)), 0.0f);
        pad.state.rt = std::max(unit(gameplay_axis(trigger_r, kPadRT)), 0.0f);
        pad.state.wheel = pad.wheel;
        pad.state.has_pull = pad.tilt && SDL_GetGamepadSensorData(p, SDL_SENSOR_ACCEL, pad.state.pull.data(), 3);
        b |= held;
        // Taking a button for the menu suppresses gameplay, but it still joins the pad.
        const uint32_t join_buttons = held | pad.menu_buttons;
        pad.join_blocked &= physical_buttons | analog;
        const bool fresh_join = pad.first_press != Impl::Pad::kNoPress || !pad.join_gate_at_poll_start;
        if (!pad.pressed && !pad.remap_needs_release && !pad.join_blocked && fresh_join && join_buttons) {
            joining.emplace_back(&pad, join_buttons);
        }
    }
    // Events can arrive for several pads between frames. A held state with no event follows them.
    std::stable_sort(joining.begin(), joining.end(), [](const auto& left, const auto& right) {
        return left.first->first_press < right.first->first_press;
    });
    for (const auto& [pad, joined_buttons] : joining) {
        pad->pressed = true;
        d.join_pad(*pad);
        const char* name = SDL_GetGamepadName(pad->pad);
        say("controllers: \"%s\" works (buttons 0x%x)", name ? name : "the controller", joined_buttons);
    }
    if (SDL_GetMouseFocus() == d.window) {
        const auto mouse = SDL_GetMouseState(nullptr, nullptr);
        if ((((mouse & ~d.consumed_mouse) | mouse_pressed) & SDL_BUTTON_LMASK) != 0) b |= kPadClick;
        d.menu_mouse_buttons |= mouse;
    } else {
        d.menu_mouse_buttons = 0;
    }
    if (d.log_input && b != d.logged) say("input: buttons 0x%05x", b);
    d.logged = b;
    d.buttons = b;
    return true;
}

bool Display::window_geometry(int& x, int& y, uint32_t& width, uint32_t& height, bool& maximized) const {
    SDL_Window* w = impl_->window;
    if (!w) return false;
    const SDL_WindowFlags flags = SDL_GetWindowFlags(w);
    if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED)) return false;
    maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    int px = 0, py = 0, pw = 0, ph = 0;
    if (!SDL_GetWindowPosition(w, &px, &py) || !SDL_GetWindowSize(w, &pw, &ph) || pw <= 0 || ph <= 0) return false;
    // Maximized: its place and size aren't the ones to come back to when it's restored, so only
    // the flag changes (the kept size is the restored window's, from before).
    if (!maximized) x = px, y = py, width = uint32_t(pw), height = uint32_t(ph);
    return true;
}

uint32_t Display::buttons() const { return impl_->buttons; }
uint32_t Display::gamepad_buttons(const std::function<uint32_t(uint32_t, uint32_t)>& filter) const {
    if (!focused()) return 0;
    uint32_t buttons = 0;
    for (const auto& pad : impl_->pads) buttons |= filter(pad.id, pad.state.buttons);
    return buttons;
}
uint32_t Display::buttons_for_menu() const {
    uint32_t buttons = impl_->buttons | impl_->menu_pad_buttons;
    if (impl_->menu_mouse_buttons & SDL_BUTTON_LMASK) buttons |= kPadClick;
    return buttons;
}
int Display::key_code(const char* name) const {
    const SDL_Scancode sc = SDL_GetScancodeFromName(name);
    return sc == SDL_SCANCODE_UNKNOWN ? -1 : static_cast<int>(sc);
}
bool Display::key_down(int code) const {
    int n = 0;
    const bool* k = keys_down(n);
    return k && code >= 0 && code < n && k[code];
}
const bool* Display::keys_down(int& count) const {
    count = focused() ? SDL_SCANCODE_COUNT : 0;
    return count ? impl_->game_keys.data() : nullptr;
}
int Display::joined_pads() const { return static_cast<int>(std::count_if(impl_->pads.begin(), impl_->pads.end(), [](const Impl::Pad& pad) { return pad.pressed; })); }
bool Display::take_player_disconnect() {
    bool disconnected = false;
    for (int place = 0; place < kPlayerPlaces; ++place) {
        auto& departed = impl_->departed_players[place];
        if (departed.empty()) continue;
        const auto* replacement = impl_->pad_at(place);
        disconnected |= !replacement || replacement->key != departed;
        departed.clear();
    }
    return disconnected;
}
bool Display::cursor_hidden() const { return impl_->cursor_idle_hidden; }
#if defined(QILIN_IOS)
// The app's only window has the input whenever the app is in front.
bool Display::focused() const { return impl_->window && !impl_->background; }
#else
// (Android's too: the other app in split screen, the notifications and a call's screen take it. The keyboard on the
// screen and the touch controls don't.)
bool Display::focused() const {
    return impl_->window && !impl_->background &&
           ((impl_->options.never_shown && impl_->options.test_input_focus) || (SDL_GetWindowFlags(impl_->window) & SDL_WINDOW_INPUT_FOCUS));
}
#endif
bool Display::in_background() const { return impl_->background; }
bool Display::take_low_memory() { return impl_->low_memory.exchange(false, std::memory_order_relaxed); }
bool Display::hidden() const {
    const Impl& d = *impl_;
    return d.window && !d.options.never_shown && (SDL_GetWindowFlags(d.window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));
}
void Display::rest(unsigned ms) {
    Impl& d = *impl_;
    // With a controller open SDL's own wait looks at it (and at every window message) a thousand times a second.
    // Looked at here, every 8 ms; the keyboard, the mouse and the window end the wait at once as ever.
    if (std::none_of(d.pads.begin(), d.pads.end(), [](const Impl::Pad& pad) { return pad.pad != nullptr; })) {
        SDL_WaitEventTimeout(nullptr, int(ms));
        return;
    }
    SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
    for (const uint64_t end = SDL_GetTicks() + ms;;) {
        SDL_UpdateGamepads();
        const uint64_t now = SDL_GetTicks();
        if (now >= end || SDL_WaitEventTimeout(nullptr, int(std::min<uint64_t>(end - now, 8)))) break;
    }
    SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "1");
}
std::vector<Display::Controller> Display::controllers() const {
    std::vector<Controller> out;
    for (const Impl::Pad& pad : impl_->pads) {
        const char* name = SDL_GetGamepadName(pad.pad);
        out.push_back({pad.key, name ? name : "Controller", pad.id});
    }
    return out;
}
void Display::set_player_controllers(const std::array<std::string, kPlayerPlaces>& identities) {
    if (impl_->selected == identities) return;
    rumble_off();
    for (size_t place = 0; place < identities.size(); ++place)
        if (impl_->selected[place] != identities[place]) impl_->departed_players[place].clear();
    impl_->selected = identities;
    impl_->remember_bound_controllers();
    impl_->fill_automatic_places();
}
void Display::reset_player_order() {
    rumble_off();
    impl_->joined.clear();
    impl_->port_pads_current = false;
    for (size_t place = 0; place < impl_->selected.size(); ++place)
        if (impl_->selected[place].empty()) impl_->departed_players[place].clear();
    for (auto& pad : impl_->pads) {
        pad.pressed = false;
        pad.join_blocked = pad.state.buttons | pad.menu_buttons;
    }
}
bool Display::pad_connected(int place) const { return impl_->pad_at(place) != nullptr; }
std::string Display::player_controller_name(int place) const {
    const Impl::Pad* pad = impl_->pad_at(place);
    const char* name = pad ? SDL_GetGamepadName(pad->pad) : nullptr;
    return name ? name : "Disconnected";
}
void Display::set_input_thresholds(unsigned stick, unsigned trigger) {
    impl_->stick_threshold = std::clamp(stick, 5u, 95u);
    impl_->trigger_threshold = std::clamp(trigger, 5u, 95u);
}
void Display::set_rumble_strength(unsigned percent) {
    percent = std::min(percent, 100u);
    if (percent != impl_->rumble_strength) { rumble_off(); impl_->rumble_strength = percent; }
}
PadState Display::pad_state(int place) const {
    const Impl::Pad* p = impl_->pad_at(place);
    if (!p) return {};
    PadState state = p->state;
    state.id = p->id;
    state.mapping_revision = p->mapping_revision;
    return state;
}
void Display::want_tilt(int place, bool wanted) {
    Impl::Pad* p = impl_->pad_at(place);
    if (!p || p->tilt == wanted) return;
    p->tilt = wanted;  // (also where there is none: asked once)
    if (SDL_GamepadHasSensor(p->pad, SDL_SENSOR_ACCEL) && !SDL_SetGamepadSensorEnabled(p->pad, SDL_SENSOR_ACCEL, wanted))
        note("controllers: its motion sensor can't be switched %s: %s", wanted ? "on" : "off", SDL_GetError());
}
bool Display::has_tilt(int place) const {
    const Impl::Pad* p = impl_->pad_at(place);
    return p && SDL_GamepadHasSensor(p->pad, SDL_SENSOR_ACCEL);
}
uint32_t Display::pad_buttons_for_menu(int place) const {
    const Impl::Pad* p = impl_->pad_at(place);
    return p ? p->state.buttons | p->menu_buttons : 0;
}

void Display::try_rumble(unsigned percent) {
    if (!focused()) return;
    const Uint16 strength = rumble_level(true, percent, 100);
    const auto now = SDL_GetTicks();
    for (auto& pad : impl_->pads) {
        pad.rumble.preview(now, strength, [&](Uint16 low, Uint16 high) {
            return SDL_RumbleGamepad(pad.pad, low, high, low || high ? 500 : 0);
        });
    }
}

// SDL's rumble runs for a set time: each call asks for a quarter of a second,
// renewed every 100 ms while it's on, so a program that stops stops the rumble.
void Display::rumble_pad(int place, bool on, unsigned percent) {
    auto* pad = impl_->pad_at(place);
    if (!pad) return;
    const Uint16 strength = rumble_level(on && focused(), impl_->rumble_strength, percent);
    pad->rumble.update(SDL_GetTicks(), strength, strength, [&](Uint16 low, Uint16 high) {
        return SDL_RumbleGamepad(pad->pad, low, high, low || high ? 250 : 0);
    });
}
void Display::rumble_off(bool keep_preview) {
    const auto now = SDL_GetTicks();
    for (auto& pad : impl_->pads) {
        pad.rumble.update(now, 0, 0, [&](Uint16 low, Uint16 high) {
            return SDL_RumbleGamepad(pad.pad, low, high, 0);
        }, keep_preview);
        impl_->stop_force(pad);
    }
}

// A wheel's force feedback is a constant force along its steering axis (SDL's haptic API: a
// wheel's motor isn't a rumble, and SDL_RumbleGamepad does nothing on most of them), changed in
// place as the game asks for another level.
bool Display::wheel_force(int place, float level) {
    auto* pad = impl_->pad_at(place);
    if (!pad || !pad->wheel || pad->haptic_unsupported) return false;
    const float scaled = focused() && std::isfinite(level) ? std::clamp(level, -1.0f, 1.0f) * float(impl_->rumble_strength) / 100.0f : 0.0f;
    const auto force = static_cast<Sint16>(std::lround(scaled * 32767.0f));
    if (force == 0) {
        impl_->stop_force(*pad);
        return pad->haptic != nullptr;
    }
    const auto now = SDL_GetTicks();
    if (now < pad->force_retry_at) return false;
    if (!pad->haptic) {
        SDL_Joystick* j = SDL_GetGamepadJoystick(pad->pad);
        if (!j || (!SDL_WasInit(SDL_INIT_HAPTIC) && !SDL_InitSubSystem(SDL_INIT_HAPTIC))) {
            pad->force_retry_at = now + 1000;
            return false;
        }
        if (SDL_IsJoystickHaptic(j)) {
            pad->haptic = SDL_OpenHapticFromJoystick(j);
            if (!pad->haptic) {
                pad->force_retry_at = now + 1000;
                return false;
            }
        }
        if (pad->haptic && !(SDL_GetHapticFeatures(pad->haptic) & SDL_HAPTIC_CONSTANT)) {
            SDL_CloseHaptic(pad->haptic);
            pad->haptic = nullptr;
        }
        const char* name = SDL_GetGamepadName(pad->pad);
        say("controllers: the steering wheel \"%s\" %s", name ? name : "?",
            pad->haptic ? "has force feedback: the game's own forces turn it" : "has no force feedback SDL can drive: it rumbles, if it can");
        pad->haptic_unsupported = !pad->haptic;
    }
    if (!pad->haptic) return false;
    if (force == pad->force && pad->effect_running) return true;
    SDL_HapticEffect e{};
    e.type = SDL_HAPTIC_CONSTANT;
    e.constant.direction.type = pad->cartesian_force ? SDL_HAPTIC_CARTESIAN : SDL_HAPTIC_STEERING_AXIS;
    if (pad->cartesian_force) e.constant.direction.dir[0] = 1;
    e.constant.length = SDL_HAPTIC_INFINITY;
    e.constant.level = force;
    if (pad->effect < 0) {
        pad->effect = SDL_CreateHapticEffect(pad->haptic, &e);
        if (pad->effect < 0 && !pad->cartesian_force) {
            e.constant.direction.type = SDL_HAPTIC_CARTESIAN;
            e.constant.direction.dir[0] = 1;
            pad->effect = SDL_CreateHapticEffect(pad->haptic, &e);
            pad->cartesian_force = pad->effect >= 0;
        }
        if (pad->effect < 0) {
            pad->force_retry_at = now + 1000;
            if (!std::exchange(pad->force_create_failed, true)) say("controllers: the steering wheel's force can't be made: %s", SDL_GetError());
            return false;
        }
        pad->force_create_failed = false;
    } else {
        bool updated = SDL_UpdateHapticEffect(pad->haptic, pad->effect, &e);
        if (!updated && !pad->cartesian_force) {
            e.constant.direction.type = SDL_HAPTIC_CARTESIAN;
            e.constant.direction.dir[0] = 1;
            updated = SDL_UpdateHapticEffect(pad->haptic, pad->effect, &e);
            pad->cartesian_force = updated;
        }
        if (!updated) {
            impl_->stop_force(*pad);
            if (pad->effect >= 0) SDL_DestroyHapticEffect(pad->haptic, pad->effect);
            pad->effect = -1;
            pad->force_retry_at = now + 100;
            return false;
        }
    }
    if (!pad->effect_running) pad->effect_running = SDL_RunHapticEffect(pad->haptic, pad->effect, 1);
    if (!pad->effect_running) {
        SDL_DestroyHapticEffect(pad->haptic, pad->effect);
        pad->effect = -1;
        pad->force_retry_at = now + 100;
        return false;
    }
    pad->force = force;
    return true;
}

bool Display::Impl::show(VkImage src, VkImageView view, uint32_t sw, uint32_t sh, float aspect, uint32_t lines) {
    Impl& d = *this;
    aspect = picture_aspect(aspect, sw, sh);
    last_image = src, last_view = view, last_w = sw, last_h = sh, last_aspect = aspect, last_lines = lines, shown_any = true;
    capture_current = false;
    VkImage dst;
    VkImageView dst_view;
    VkExtent2D dst_size;
    uint32_t index = 0;
    bool acquire_suboptimal = false;
    if (d.window) {
        if (d.background || (!d.options.never_shown && (SDL_GetWindowFlags(d.window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)))) {
            d.watch.idle();
            if (!d.background) d.wait_hidden();
            return false;
        }
        if (g_surface_renewed.exchange(false)) d.need_rebuild = d.surface_stale = true, d.suboptimal_rebuilds = 0;
        if (std::exchange(d.check_size, false) && !d.need_rebuild) d.need_rebuild = !d.size_kept();
        if (d.swapchain && !d.need_rebuild)
            if (const VkPresentModeKHR wanted = d.wanted_mode(); wanted != d.mode_now) {
                if (std::find(d.switchable.begin(), d.switchable.end(), wanted) != d.switchable.end()) d.mode_now = wanted;  // (with this present)
                else d.need_rebuild = true;
            }
        if ((d.need_rebuild || !d.swapchain) && !d.build_swapchain()) {
            if (d.surface && (d.extent.width == 0 || d.extent.height == 0)) d.watch.idle();
            else (void)d.not_shown(d.surface ? "the window's images can't be made" : "the system gives no surface for the window");
            d.wait_hidden();
            return false;
        }
        if (d.extent.width == 0 || d.extent.height == 0 || !d.swapchain) {  // minimised, or no height (build_swapchain stops at either)
            d.watch.idle();
            d.wait_hidden();
            return false;
        }
        const auto waited_from = std::chrono::steady_clock::now();
        bool present_timed_out = false;
        if (d.gpu.present_wait && d.mode_now == VK_PRESENT_MODE_FIFO_KHR && d.picture.low_latency && d.waitable_id && !d.acquire_stuck) {
            // Bounded: a display that stops refreshing (asleep, covered) only costs 50 ms.
            const rt::flight::Scope held(kDisplayWait);
            const VkResult w = vkWaitForPresentKHR(d.gpu.device, d.swapchain, d.waitable_id, 50'000'000);
#if !defined(_WIN32)
            // (It came while we waited: that was a vblank.)
            if (w == VK_SUCCESS && !d.gpu.display_timing && std::chrono::steady_clock::now() - waited_from > std::chrono::microseconds(200))
                d.saw_picture(Impl::steady_ns());
#endif
            if (w == VK_ERROR_OUT_OF_DATE_KHR) {
                d.need_rebuild = true, d.rebuild_why = result_name(w);
                return d.not_shown("the window's images are out of date as soon as they are made");
            }
            if (w == VK_ERROR_SURFACE_LOST_KHR) {
                d.recreate_surface();
                return d.not_shown("the window's surface is lost");
            }
            present_timed_out = w == VK_TIMEOUT;
            if (d.refused(w, "vkWaitForPresentKHR")) return d.not_shown("the window's images are refused");
            if (!present_timed_out && w != VK_SUBOPTIMAL_KHR) check(w, "vkWaitForPresentKHR");
        }
        // Bounded too: a compositor that stops releasing images (a covered window on some
        // Wayland ones, a display asleep) drops this picture instead of stopping the game. Once
        // one has timed out, the next ones only ask (no wait, and no wait for the last present,
        // which isn't shown either) until an image comes again, paced as a minimised window is:
        // the quarter second is paid once, not by every picture (4 a second, the game crawling).
        rt::flight::begin(kDisplayWait);
        const VkResult r = d.refuse_acquires > 0 ? (--d.refuse_acquires, VK_ERROR_UNKNOWN) :
            vkAcquireNextImageKHR(d.gpu.device, d.swapchain, d.acquire_stuck || present_timed_out ? 0 : 250'000'000, d.acquired, VK_NULL_HANDLE, &index);
        rt::flight::begin(kPresent);
        const bool was_stuck = std::exchange(d.acquire_stuck, r == VK_TIMEOUT || r == VK_NOT_READY);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            d.need_rebuild = true, d.rebuild_why = result_name(r);
            return d.not_shown("the window's images are out of date as soon as they are made");
        }
        if (r == VK_ERROR_SURFACE_LOST_KHR) {
            d.recreate_surface();
            return d.not_shown("the window's surface is lost");
        }
        if (d.acquire_stuck) {  // (the semaphore wasn't signalled: nothing to undo)
            if (was_stuck) d.wait_hidden();
            (void)d.not_shown("the display hands no image back to draw in (asleep, or the window covered?)");
            if (d.watch.remake(std::chrono::steady_clock::now())) d.need_rebuild = true, d.rebuild_why = "no image came back";
            return false;
        }
        if (d.refused(r, "vkAcquireNextImageKHR")) return d.not_shown("the window's images are refused");
        acquire_suboptimal = r == VK_SUBOPTIMAL_KHR;
        if (!acquire_suboptimal) check(r, "vkAcquireNextImageKHR");
        // This image's last present done with its semaphore, before it is signalled again (at once:
        // the image came back), and its fence ready for this one.
        if (d.present_fences && d.wait_presented(&d.presented[index], 1))
            check(vkResetFences(d.gpu.device, 1, &d.presented[index]), "vkResetFences");
        d.present_stats.wait_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waited_from).count();
        dst = d.swap_images[index];
        dst_view = d.swap_views[index];
        dst_size = d.extent;
    } else {
        dst = d.target.image;
        dst_view = d.target.view;
        dst_size = {d.target.width, d.target.height};
    }
    // The source, through the passes and the sampler the settings ask for
    // (the fence was waited for: the sets aren't in use).
    const auto picture_rect = d.place(dst_size, aspect, lines);
    if (d.shot.image && ++d.shot_idle > 600) d.drop_shot();
    d.prepare(src ? view : d.frame.view, sw, sh, dst_size, picture_rect, d.looks, d.still);

    check(vkResetFences(d.gpu.device, 1, &d.done), "vkResetFences");
    check(vkResetCommandBuffer(d.cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(d.cmd, &bi), "vkBeginCommandBuffer");
    d.record(dst, dst_view, dst_size, picture_rect,
             d.window ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, aspect, lines, src, true);
    check(vkEndCommandBuffer(d.cmd), "vkEndCommandBuffer");

    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = d.cmd;
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = d.acquired;
    wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;  // (record: nothing touches the image before)
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    if (d.window) {
        signal.semaphore = d.rendered[index];
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &wait;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &signal;
    }
    queue_submit(d.gpu, si, d.done);
    if (!d.window) d.headless_pixels_ready = true;
    if (d.window) {
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &d.rendered[index];
        pi.swapchainCount = 1;
        pi.pSwapchains = &d.swapchain;
        pi.pImageIndices = &index;
        const uint64_t id = ++d.present_id;
        VkPresentIdKHR pid{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
        pid.swapchainCount = 1;
        pid.pPresentIds = &id;
        if (d.gpu.present_wait) pi.pNext = &pid;
        VkSwapchainPresentFenceInfoEXT fenced{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT};
        if (d.present_fences) {
            fenced.swapchainCount = 1;
            fenced.pFences = &d.presented[index];
            fenced.pNext = pi.pNext;
            pi.pNext = &fenced;
        }
        VkSwapchainPresentModeInfoEXT with_mode{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT};
        if (d.switchable.size() > 1) {
            with_mode.swapchainCount = 1;
            with_mode.pPresentModes = &d.mode_now;
            with_mode.pNext = pi.pNext;
            pi.pNext = &with_mode;
        }
        VkPresentTimeGOOGLE time{};
        time.presentID = uint32_t(id);
        VkPresentTimesInfoGOOGLE times_info{VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};
        if (d.gpu.display_timing) {
            times_info.swapchainCount = 1;
            times_info.pTimes = &time;
            times_info.pNext = pi.pNext;
            pi.pNext = &times_info;
        }
        VkResult r = vkQueuePresentKHR(d.gpu.queue, &pi);
        if (d.refuse_presents > 0) --d.refuse_presents, r = VK_ERROR_INITIALIZATION_FAILED;
        if (r != VK_SUCCESS) d.rebuild_why = result_name(r);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) d.need_rebuild = true;
        else if (r == VK_SUBOPTIMAL_KHR || (r == VK_SUCCESS && acquire_suboptimal)) {
            if (d.suboptimal_rebuilds < 3) {
                ++d.suboptimal_rebuilds;
                d.need_rebuild = true;
            }
        }
        else if (r == VK_ERROR_SURFACE_LOST_KHR) d.recreate_surface();
        else if (!d.refused(r, "vkQueuePresentKHR")) {
            check(r, "vkQueuePresentKHR");
            d.suboptimal_rebuilds = 0;
        }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
            return d.not_shown(r == VK_ERROR_OUT_OF_DATE_KHR ? "the window's images are out of date as soon as they are made"
                                                             : "the window's surface is lost");
        if (const std::string said = d.watch.shown(std::chrono::steady_clock::now()); !said.empty()) note("display: %s", said.c_str());
        d.waitable_id = id;
        d.surface_tries.shown(), d.window_refused.worked();
        d.hidden_next = {};
        ++d.present_stats.presents;
        d.look_for_vblank(id);
    }
    d.pic_x = float(picture_rect.offset.x), d.pic_y = float(picture_rect.offset.y);
    d.pic_w = float(picture_rect.extent.width), d.pic_h = float(picture_rect.extent.height);
    capture_current = true;
    return true;
}

bool Display::present(uint32_t width, uint32_t height, const uint8_t* rgba, float aspect, uint32_t lines) {
    Impl& d = *impl_;
    if (!rgba || !picture_size_fits(width, height, d.gpu.properties.limits.maxImageDimension2D)) {
        d.counting = false;
        return false;
    }
    if (d.background) {  // no uploads or GPU waits while the app is suspended
        d.counting = false;
        return false;
    }
    wait_fence(d.gpu.device, d.done, "the picture on its way to the window");
    const VkDeviceSize bytes = VkDeviceSize{width} * height * 4;
    if (d.staging.size < bytes) {
        d.staging.destroy(d.gpu);
        d.staging = Buffer::try_make(d.gpu, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
    }
    if (d.frame.width != width || d.frame.height != height) {
        d.frame.destroy(d.gpu);
        d.frame = Image::try_create(d.gpu, width, height, kFrameFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    }
    if (!d.staging.buffer || !d.frame.image) {  // no memory for it: this picture isn't shown, the next tries again
        if (!d.last_image) d.shown_any = false;  // (the last one was in what was given back)
        d.counting = false;
        return false;
    }
    std::memcpy(d.staging.mapped, rgba, bytes);
    const bool shown = d.show(VK_NULL_HANDLE, VK_NULL_HANDLE, width, height, aspect, lines);
    if (shown) d.count_new();
    else d.counting = false;
    return shown;
}

bool Display::present_image(VkImage image, VkImageView view, uint32_t width, uint32_t height, float aspect, uint32_t lines) {
    Impl& d = *impl_;
    if (!image || !view || !picture_size_fits(width, height, d.gpu.properties.limits.maxImageDimension2D)) {
        d.counting = false;
        return false;
    }
    if (d.background) {  // no uploads or GPU waits while the app is suspended
        d.counting = false;
        return false;
    }
    wait_fence(d.gpu.device, d.done, "the picture on its way to the window");
    const bool shown = d.show(image, view, width, height, aspect, lines);
    if (shown) d.count_new();
    else d.counting = false;
    return shown;
}

void Display::surface_renewed() { g_surface_renewed.store(true); }
void Display::lose_surfaces_for_test(int n) { impl_->lose_surfaces = n; }
void Display::refuse_pictures_for_test(int acquires, int presents) { impl_->refuse_acquires = acquires, impl_->refuse_presents = presents; }
void Display::refuse_swapchains_for_test(int n) {
    impl_->refuse_swapchains = n;
    impl_->need_rebuild = true;
}
void Display::measure_passes(bool on) {
    Impl& d = *impl_;
    wait_fence(d.gpu.device, d.done, "the picture on its way to the window");
    d.stamps.destroy(d.gpu);
    if (on) d.stamps.create(d.gpu);
}
std::vector<Display::PassTime> Display::pass_times() {
    Impl& d = *impl_;
    std::vector<PassTime> out;
    if (!d.stamps.on()) return out;
    wait_fence(d.gpu.device, d.done, "the picture on its way to the window");
    d.stamps.read(d.gpu, [&](const char* what, double ms) { out.push_back({what, ms}); });
    return out;
}

Display::PresentStats Display::take_present_stats() {
    const PresentStats s = impl_->present_stats;
    impl_->present_stats = {};
    return s;
}
const FrameTimes& Display::frame_times() const { return impl_->times; }

Display::CardWait Display::wait_for_card(const std::function<bool(unsigned none_yet)>& step) {
    using clock = std::chrono::steady_clock;
    Impl& d = *impl_;
    d.drop_device(true);
    const std::string title = d.window ? SDL_GetWindowTitle(d.window) : "";
    const auto from = clock::now();
    auto look = from;
    CardWait end = CardWait::Back;
    for (unsigned none = 0;;) {
        if (!poll() || !step(none)) {
            end = CardWait::Closed;
            break;
        }
        if (clock::now() >= look) {
            if (Gpu::wait_for_driver(0)) break;
            if (++none == 1 && d.window) SDL_SetWindowTitle(d.window, (title + " (waiting for the graphics driver)").c_str());
            if (!d.window && clock::now() - from > std::chrono::seconds(90)) {
                end = CardWait::None;
                break;
            }
            look = clock::now() + std::chrono::milliseconds(500);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (d.window) SDL_SetWindowTitle(d.window, title.c_str());
    return end;
}

void Display::renew_device() {
    Impl& d = *impl_;
    d.drop_device(true);
    if (!Gpu::wait_for_driver(15'000)) note("display: no graphics driver answers after 15 s: trying it all the same");
    d.make_device();
}

void Display::present_again() {
    Impl& d = *impl_;
    d.counting = false;  // the pause isn't a frame time
    if (d.background) {
        d.counting = false;
        return;
    }
    wait_fence(d.gpu.device, d.done, "the picture on its way to the window");
    if (!d.shown_any) {  // nothing yet: black
        static const uint8_t black[4] = {0, 0, 0, 255};
        present(1, 1, black, 4.0f / 3.0f, 0);
        d.counting = false;  // the startup placeholder is not a game frame
        return;
    }
    d.still = d.paused = true;
    d.show(d.last_image, d.last_view, d.last_w, d.last_h, d.last_aspect, d.last_lines);
    d.still = false;
}

bool Display::seen_vblank(uint64_t& vblank_ns, uint64_t& period_ns) const {
    const Impl& d = *impl_;
    if (!d.window || !d.vblanks.steady(Impl::steady_ns())) return false;
    vblank_ns = d.vblanks.vblank_ns(), period_ns = d.vblanks.period_ns();
    return true;
}

Gpu& Display::gpu() { return impl_->gpu; }
VkPipelineCache Display::pipeline_cache() const { return impl_->pipeline_cache; }
void Display::set_pipeline_cache(VkPipelineCache cache) {
    impl_->pipeline_cache = cache;
    impl_->post.set_pipeline_cache(cache);
}

// An image of ours (in TRANSFER_SRC_OPTIMAL layout) copied into `out`, for the CPU to read once the commands are done.
static void record_read(VkCommandBuffer cmd, const Image& image, const Buffer& out) {
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {image.width, image.height, 1};
    vkCmdCopyImageToBuffer(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer, 1, &region);
    VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &host;
    vkCmdPipelineBarrier2(cmd, &dep);
}

// An image of ours (in TRANSFER_SRC_OPTIMAL layout, nothing in flight) as RGBA8 bytes.
static std::vector<uint8_t> read_image(const Gpu& gpu, VkCommandBuffer cmd, VkFence done, const Image& image) {
    Buffer out = Buffer::readback(gpu, VkDeviceSize{image.width} * image.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    check(vkResetFences(gpu.device, 1, &done), "vkResetFences");
    check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    record_read(cmd, image, out);
    check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    queue_submit(gpu, si, done);
    wait_fence(gpu.device, done, "a read back picture");
    const auto* p = static_cast<const uint8_t*>(out.mapped);
    std::vector<uint8_t> pixels(p, p + out.size);
    out.destroy(gpu);
    return pixels;
}

std::vector<uint8_t> Display::read_back() {
    Impl& d = *impl_;
    if (d.window) die("read_back is for headless displays");
    if (!d.headless_pixels_ready) return {};
    wait_fence(d.gpu.device, d.done, "the picture on its way to the window");
    return read_image(d.gpu, d.cmd, d.done, d.target);
}

std::vector<uint8_t> Display::capture(uint32_t& width, uint32_t& height, uint32_t max_pixels, bool with_overlay) {
    Impl& d = *impl_;
    VkExtent2D size = d.window ? d.extent : VkExtent2D{d.target.width, d.target.height};
    width = height = 0;
    if (!d.gpu.device || d.background || !d.shown_any || !d.capture_current || !size.width || !size.height) return {};
    if (const uint64_t pixels = uint64_t{size.width} * size.height; max_pixels && pixels > max_pixels) {
        const double scale = std::sqrt(double(max_pixels) / double(pixels));
        size.width = std::max(1u, static_cast<uint32_t>(size.width * scale));
        size.height = std::max(1u, static_cast<uint32_t>(size.height * scale));
        // With a one-pixel edge the minimum can exceed the area calculated above.
        size.height = std::min(size.height, max_pixels);
        size.width = std::min(size.width, max_pixels / size.height);
    }
    width = size.width, height = size.height;
    wait_fence(d.gpu.device, d.done, "the picture on its way to the window");
    // (The overlay is drawn for the window's own format, and nothing else.)
    const bool as_window = with_overlay && d.window && size.width == d.extent.width && size.height == d.extent.height && (d.swap_format == VK_FORMAT_B8G8R8A8_UNORM || d.swap_format == VK_FORMAT_R8G8B8A8_UNORM);
    const VkFormat format = as_window ? d.swap_format : kFrameFormat;
    if (d.shot.width != size.width || d.shot.height != size.height || d.shot_format != format) {
        d.shot.destroy(d.gpu);
        d.shot_format = format;
        d.shot = Image::try_create(d.gpu, size.width, size.height, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    }
    const VkDeviceSize bytes = VkDeviceSize{size.width} * size.height * 4;
    if (d.shot_pixels.size != bytes) {
        d.shot_pixels.destroy(d.gpu);
        d.shot_pixels = Buffer::try_make(d.gpu, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
    }
    std::vector<uint8_t> out;
    try {
        out.resize(bytes);
    } catch (const std::bad_alloc&) {
    }
    if (!d.shot.image || !d.shot_pixels.buffer || out.empty()) {  // no memory for a screenshot: none, and the game goes on
        d.drop_shot();
        note("no memory for a picture of the screen at %ux%u", size.width, size.height);
        return {};
    }
    d.shot_idle = 0;
    d.set_format(d.shot_looks, format);
    // The last picture again, as show() draws it, into the capture's own image.
    const auto picture_rect = d.place(size, d.last_aspect, d.last_lines);
    d.prepare(d.last_image ? d.last_view : d.frame.view, d.last_w, d.last_h, size, picture_rect, d.shot_looks);
    check(vkResetFences(d.gpu.device, 1, &d.done), "vkResetFences");
    check(vkResetCommandBuffer(d.cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(d.cmd, &bi), "vkBeginCommandBuffer");
    d.record(d.shot.image, d.shot.view, size, picture_rect, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d.last_aspect, d.last_lines, d.last_image, as_window);
    record_read(d.cmd, d.shot, d.shot_pixels);  // (drawn and read back in one go: the game's thread waited for the GPU twice)
    check(vkEndCommandBuffer(d.cmd), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = d.cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    queue_submit(d.gpu, si, d.done);
    wait_fence(d.gpu.device, d.done, "a capture of the picture");
    std::memcpy(out.data(), d.shot_pixels.mapped, bytes);
    if (format == VK_FORMAT_B8G8R8A8_UNORM)
        for (size_t i = 0; i + 3 < out.size(); i += 4) std::swap(out[i], out[i + 2]);
    return out;
}

bool Display::fsr_available() const { return impl_->post.fsr_available(); }

const std::string& Display::device_name() const { return impl_->gpu.name; }

void Display::set_picture(const Picture& p) {
    const Picture defaults;
    const auto strength = [](float value, float fallback) {
        return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
    };
    impl_->picture = p;
    impl_->picture.scanlines = strength(p.scanlines, defaults.scanlines);
    impl_->picture.mask = strength(p.mask, defaults.mask);
    impl_->picture.sharpness = strength(p.sharpness, defaults.sharpness);
    impl_->colours = colours_of(p);
}
const Picture& Display::picture() const { return impl_->picture; }

#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
bool Display::fullscreen() const { return impl_->window != nullptr; }  // the whole screen, always
#else
bool Display::fullscreen() const { return impl_->window && (SDL_GetWindowFlags(impl_->window) & SDL_WINDOW_FULLSCREEN) != 0; }
#endif
// The fullscreen mode for even frames: the desktop's (borderless) when its
// refresh is a whole multiple of the console's current video rate within
// half a percent (pacing.hpp), or with variable refresh; else the highest
// mode at the same size that is, if any. On display `id`.
static const SDL_DisplayMode* even_mode(SDL_DisplayID id, const Picture& p, double field_hz, std::string& why) {
    const SDL_DisplayMode* desk = SDL_GetDesktopDisplayMode(id);
    if (!desk || p.variable_refresh || !p.match_refresh || !p.vsync) return nullptr;
    const auto hz = [](const SDL_DisplayMode& m) {
        return display_refresh(m.refresh_rate_numerator, m.refresh_rate_denominator, m.refresh_rate).hz();
    };
    if (even_refresh(hz(*desk), field_hz)) return nullptr;
    int n = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(id, &n);
    std::vector<const SDL_DisplayMode*> alike;
    std::vector<double> rates;
    for (int i = 0; modes && i < n; ++i)
        // (Of the same pixel density too: a Retina desktop's plain mode of the same size has a quarter of the pixels.)
        if (modes[i]->w == desk->w && modes[i]->h == desk->h && modes[i]->pixel_density == desk->pixel_density)
            alike.push_back(modes[i]), rates.push_back(hz(*modes[i]));
    const int at = pick_even_mode(hz(*desk), rates.data(), int(rates.size()), field_hz);
    const SDL_DisplayMode* best = at < 0 ? nullptr : alike[size_t(at)];
    const int times = field_hz < 55 ? 50 : 60;
    char line[320];
    if (best)
        std::snprintf(line, sizeof line, "fullscreen at %dx%d %.2f Hz: the desktop's %.2f Hz isn't a multiple of %d Hz (frames would be uneven)",
                      best->w, best->h, hz(*best), hz(*desk), times);
    else
        std::snprintf(line, sizeof line, "the desktop's %.2f Hz isn't a multiple of %d Hz and the display has no mode at %dx%d that is: "
                      "frames are uneven (variable refresh, if the display has it, shows them evenly)",
                      hz(*desk), times, desk->w, desk->h);
    why = line;
    static SDL_DisplayMode chosen;  // SDL keeps a pointer to the mode it's given only for the call
    if (best) chosen = *best;
    SDL_free(modes);
    return best ? &chosen : nullptr;
}

bool Display::set_fullscreen(bool on) {
    if (!impl_->window) return false;
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
    (void)on;
    return true;  // the whole screen, always: no modes to choose
#endif
    // (In Steam's game mode over the whole screen whatever is asked: a smaller window would be blurred up to it.)
    on = on || steam_game_mode();
    return fullscreen_on(on, SDL_GetDisplayForWindow(impl_->window));
}

// A mode is its display's: SDL takes the window to the display of the mode it's given.
bool Display::fullscreen_on(bool on, uint32_t display) {
    Impl& d = *impl_;
    std::string why;
    // (Steam's game mode has the screen itself and only pretends to change its mode.)
    const auto* mode = on && !steam_game_mode() ? even_mode(display, d.picture, d.field_hz, why) : nullptr;
    const auto* previous_mode = SDL_GetWindowFullscreenMode(d.window);
    const std::optional<SDL_DisplayMode> previous = previous_mode ? std::optional{*previous_mode} : std::nullopt;
    d.mode_note = why;
    bool changed = (!on || SDL_SetWindowFullscreenMode(d.window, mode)) && SDL_SetWindowFullscreen(d.window, on);
    if (!changed && mode) {
        const std::string reason = SDL_GetError();
        changed = SDL_SetWindowFullscreenMode(d.window, nullptr) && SDL_SetWindowFullscreen(d.window, true);
        if (changed) {
            d.mode_note = "The requested refresh mode was refused. Using borderless full screen. " + reason;
            note("display: %s", d.mode_note.c_str());
        }
    }
    if (!changed) {
        d.mode_note = std::string("The window mode couldn't change. ") + SDL_GetError();
        if (on) SDL_SetWindowFullscreenMode(d.window, previous ? &*previous : nullptr);
        note("display: %s", d.mode_note.c_str());
        return false;
    }
    if (!on) SDL_SetWindowFullscreenMode(d.window, nullptr);
    d.fullscreen_display = display;
    d.reset_vblank_clock();
    return true;
}
bool Display::set_field_rate(double hz) {
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
    (void)hz;
    return false;  // (no modes to choose)
#endif
    if (hz == std::exchange(impl_->field_hz, hz) || !fullscreen()) return false;
    return fullscreen_on(true, SDL_GetDisplayForWindow(impl_->window));
}
const std::string& Display::mode_note() const { return impl_->mode_note; }
bool Display::take_fullscreen_changed() { return std::exchange(impl_->fullscreen_changed, false); }

std::vector<std::string> Display::monitors() const {
    std::vector<std::string> out;
    if (!impl_->window) return out;
    for (auto& display : named_displays()) out.push_back(std::move(display.second));
    return out;
}
bool Display::move_to(const std::string& monitor) {
    SDL_Window* w = impl_->window;
    if (!w) return false;
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
    (void)monitor;
    return false;  // one screen: the app's
#endif
    const SDL_DisplayID id = display_named(monitor, false);
    const SDL_DisplayID old = SDL_GetDisplayForWindow(w);
    if (!id) return false;
    if (id == old) return true;
    const bool full = fullscreen();
    const bool maximized = (SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED) != 0;
    if (full && !fullscreen_on(false, old)) return false;
    if (full && !SDL_SyncWindow(w)) {
        fullscreen_on(true, old);
        return false;
    }
    if (maximized && (!SDL_RestoreWindow(w) || !SDL_SyncWindow(w))) {
        if (full) fullscreen_on(true, old);
        return false;
    }
    int old_x = 0, old_y = 0;
    const bool have_position = SDL_GetWindowPosition(w, &old_x, &old_y);
    const int at = int(SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    if (!SDL_SetWindowPosition(w, at, at) || !SDL_SyncWindow(w) || SDL_GetDisplayForWindow(w) != id) {
        if (have_position) SDL_SetWindowPosition(w, old_x, old_y);
        if (maximized) SDL_MaximizeWindow(w);
        if (full) fullscreen_on(true, old);
        impl_->mode_note = "The window couldn't move to the selected display.";
        note("display: %s", impl_->mode_note.c_str());
        return false;
    }
    // Fit only after the window manager confirms that the window moved.
    if (SDL_Rect free_area{}; SDL_GetDisplayUsableBounds(id, &free_area)) {
        int ww = 0, wh = 0;
        if (SDL_GetWindowSize(w, &ww, &wh) && ww > 0 && wh > 0) {
            const WindowSize size = fit_window(uint32_t(ww), uint32_t(wh), free_area.w, free_area.h, 0.9);
            if ((int(size.width) != ww || int(size.height) != wh) && SDL_SetWindowSize(w, int(size.width), int(size.height)))
                SDL_SetWindowPosition(w, at, at);
        }
    }
    if (maximized) SDL_MaximizeWindow(w);
    if (full) fullscreen_on(true, id);
    return true;
}

void* Display::sdl_window() const { return impl_->window; }
VkFormat Display::swap_format() const { return impl_->window ? impl_->swap_format : VK_FORMAT_UNDEFINED; }
uint32_t Display::swap_image_count() const { return static_cast<uint32_t>(impl_->swap_images.size()); }
void Display::set_event_hook(std::function<bool(const void*)> hook) { impl_->hook = std::move(hook); }
// The system's word on the app itself (iPadOS, Android): SDL queues none of these events, it only tells its event watches,
// as the system may stop the app the moment they return. poll looked for them in the queue, where they never came, so the
// game and its sound went on behind the home screen.
bool Display::Impl::app_event_watch(void* user, SDL_Event* event) {
    Impl& d = *static_cast<Impl*>(user);
    switch (event->type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
    case SDL_EVENT_DID_ENTER_BACKGROUND:
    case SDL_EVENT_TERMINATING:
        if (std::this_thread::get_id() != d.loop_thread) break;
        // iPadOS allows no GPU work in the background, and Android takes the window's surface away: from "will enter the
        // background" (the app no longer in front: Control Centre, a call, the home screen) nothing is presented, and what
        // was submitted is let finish. The caller stops its own drawing too (in_background).
        g_app_away = true;
        if (!std::exchange(d.background, true)) {
            d.finish_submitted();
            say("the app is in the background: the game is paused");
            if (d.on_background) d.on_background();
        }
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        if (std::this_thread::get_id() != d.loop_thread) break;
        g_app_away = false;
        // The window's images are made again (they may have changed size, or be out of date).
        if (std::exchange(d.background, false)) {
            d.need_rebuild = true, d.suboptimal_rebuilds = 0;
#if defined(QILIN_ANDROID)
            d.surface_stale = true;
#endif
            say("the app is in front again: the game goes on");
        }
        break;
    case SDL_EVENT_LOW_MEMORY: d.low_memory.store(true, std::memory_order_relaxed); break;
    case SDL_EVENT_WILL_ENTER_FOREGROUND: break;
    default: return true;
    }
    // Into the queue, for poll and the menu, in its place among the others. (Not SDL_PushEvent, which would come back here.)
    if (!event->common.timestamp) event->common.timestamp = SDL_GetTicksNS();
    (void)SDL_PeepEvents(event, 1, SDL_ADDEVENT, 0, 0);
    return true;
}
// Everything submitted so far finished, two seconds at the most: vkDeviceWaitIdle has no limit, and the system ends an app
// that keeps it waiting as it leaves the front. (A device that is lost is found out by the next picture.)
void Display::Impl::finish_submitted() {
    if (!gpu.device) return;
    const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence all = VK_NULL_HANDLE;
    if (vkCreateFence(gpu.device, &fi, nullptr, &all) != VK_SUCCESS) return;
    VkResult r = vkQueueSubmit2(gpu.queue, 0, nullptr, all);
    if (r == VK_SUCCESS && (r = vkWaitForFences(gpu.device, 1, &all, VK_TRUE, 2'000'000'000)) == VK_TIMEOUT) {
        say("the graphics card hasn't finished the last pictures in two seconds: left to it");
        return;  // (the fence too: it is still the card's)
    }
    vkDestroyFence(gpu.device, all, nullptr);
}
void Display::set_background_step(std::function<void()> step) { impl_->on_background = std::move(step); }

// Windows runs a window's move and resize in a loop of its own, inside the message pump: poll's
// SDL_PollEvent didn't return until the mouse was let go, so nothing took the game's frames, the
// GPU thread waited for the main thread and the game for the GPU thread, and the game, its
// pictures and its sound stood still for as long as the window was held. SDL ticks that loop
// (every 10 ms or so) with an expose event marked as a live resize, which an event watch sees as it
// is sent: set_live_resize's step runs then.
void Display::set_live_resize(std::function<void()> step) {
    Impl& d = *impl_;
    d.live_step = std::move(step);
    if (d.live_watch || !d.window) return;
    const SDL_EventFilter watch = [](void* user, SDL_Event* e) -> bool {
        Impl& w = *static_cast<Impl*>(user);
        if (e->type != SDL_EVENT_WINDOW_EXPOSED || e->window.data1 != 1 || !w.window || e->window.windowID != SDL_GetWindowID(w.window))
            return true;
        if (!w.live_step || w.in_live_step) return true;
        // (Nothing renews or ends a rumble while the window is held: it hummed for as long.)
        if (const uint64_t now = SDL_GetTicks(); now - std::exchange(w.live_at, now) > 250)
            for (Impl::Pad& pad : w.pads)
                if (pad.pad) SDL_RumbleGamepad(pad.pad, 0, 0, 0);
        w.in_live_step = true;
        w.live_step();
        w.in_live_step = false;
        return true;
    };
    if (SDL_AddEventWatch(watch, &d)) d.live_watch = watch;
}
void Display::set_overlay(std::function<void(VkCommandBuffer)> overlay) { impl_->overlay = std::move(overlay); }

}  // namespace qilin::host
