// The window and what's shown in it: SDL3 for the window and its events,
// Vulkan to present. Headless, it draws into an image of its own instead, for
// tests and for machines without a display.
//
// The picture is drawn into the window through a look (plain, or a CRT
// television), at a size the settings choose, after anti-aliasing and
// upscaling where they ask for them (SMAA, FSR 1), and anything drawn over
// it (the settings menu) after. F11 or Alt+Enter switch borderless full screen.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "qilin/host/pad.hpp"
#include "qilin/host/frame_times.hpp"
#include "qilin/host/picture.hpp"
#include "qilin/host/vulkan.hpp"

namespace qilin::host {

inline constexpr int kPlayerPlaces = 4;  // the controllers that can each play a port of their own

class Display {
public:
    struct Options {
        const char* title = "Mario Kart: Double Dash!!";
        uint32_t width = 960, height = 720;  // the window's, or the headless target's, size
        // Where the window's top left corner was last left (kCentered: in the middle of its display), and
        // whether it was maximized; `size_kept`: width and height are the player's own.
        static constexpr int kCentered = -32768;
        int x = kCentered, y = kCentered;
        bool maximized = false, size_kept = false;
        bool headless = false;
        bool never_shown = false;             // tests: a window with its swapchain that stays hidden, and is presented to all the same
        bool test_input_focus = false;        // let virtual controller tests poll a hidden window without stealing the desktop's focus
        bool fullscreen = false;              // borderless, at the desktop's mode
        std::string monitor;                  // the display's name; empty or missing: the main one
        Picture picture;
        std::filesystem::path controller_history;
    };
    explicit Display(const Options& options);
    ~Display();
    Display(const Display&) = delete;
    Display& operator=(const Display&) = delete;

    // Handle the window's events. False once the player has closed it.
    bool poll();
    // Every controller SDL lists is opened (the first listed can be a virtual
    // pad or a wheel's base, with the player's real one after it).
    // The buttons held on all of them together and the mouse's left button
    // (PadButton bits), as of the last poll.
    uint32_t buttons() const;
    // Physical mouse input also remains available to the settings controls.
    uint32_t buttons_for_menu() const;
    // Whose controller is whose: four places, each with a controller of its
    // own. A place set to a device's identity (Controller::key) is that
    // device's; one left empty is automatic: the controllers nobody named,
    // in the order each first had a button pressed (a controller nobody
    // touches never joins; one unplugged leaves its place reserved, so the
    // other players do not change places; plugged in again, it has its place
    // back); "none": no controller.
    struct Controller { std::string key, name; uint32_t id; };
    std::vector<Controller> controllers() const;
    void set_player_controllers(const std::array<std::string, kPlayerPlaces>& identities);
    void reset_player_order();
    int joined_pads() const;  // how many have had a button pressed
    bool take_player_disconnect();
    uint32_t gamepad_buttons(const std::function<uint32_t(uint32_t, uint32_t)>& filter) const;
    bool pad_connected(int place) const;
    std::string player_controller_name(int place) const;
    // The controller at a place, as of the last poll (not connected: at rest).
    PadState pad_state(int place) const;
    // Whether that place's controller is asked for its tilt (PadState::pull): its motion sensor, if it has one, is on
    // only then (it shortens a wireless controller's battery).
    void want_tilt(int place, bool wanted);
    bool has_tilt(int place) const;  // it has such a sensor
    // That controller's buttons (PadButton bits) with the presses the event
    // hook took (the settings menu's) put back, as buttons_for_menu does for
    // all of them together: what binding by pressing reads.
    uint32_t pad_buttons_for_menu(int place) const;
    bool focused() const;
    // The mouse cursor hidden after three idle seconds over this window; the mouse brings it back.
    bool cursor_hidden() const;
    // iPadOS and iOS: the app isn't in front (the system's "will enter the
    // background" until "did enter the foreground", as of the last poll).
    // Nothing is presented meanwhile (the system allows no GPU work there);
    // the caller should stop its own drawing too. Always false elsewhere.
    bool in_background() const;
    // iPadOS and Android: whether the system has asked its apps to give memory back since the last call. One that
    // keeps much of it may be ended.
    bool take_low_memory();
    // Minimised or hidden: nothing presented is seen.
    bool hidden() const;
    // Waits until something happens (a key, the mouse, a controller, the window), `ms` at most: for a still picture.
    void rest(unsigned ms);
    // Run as the app leaves the front, or the system ends it, before the system may stop it (which it does without another
    // word): what is only in memory is written there. Inside poll().
    void set_background_step(std::function<void()> step);
    // Where a stick's direction and a trigger count as buttons (percent of their travel, 5-95).
    void set_input_thresholds(unsigned stick, unsigned trigger);
    void set_rumble_strength(unsigned percent);
    // Half a second of rumble at that strength on every controller (the menu's Try it).
    void try_rumble(unsigned percent);
    // A key by its SDL name ("X", "Space", "Left Shift"): a code for key_down,
    // or -1 if there's no such key. Whether it's held, as of the last poll
    // (never, headless).
    int key_code(const char* name) const;
    bool key_down(int code) const;
    // Every key at once, by code: the keyboard as of the last poll, or null without the focus
    // (or headless), when no key is held. For a caller looking at many keys each pass, as
    // key_down asks for the window's focus each time.
    const bool* keys_down(int& count) const;
    // Rumble, on or off: on the controller at a place, or off on every one.
    void rumble_pad(int place, bool on, unsigned percent = 100);  // (`percent` of set_rumble_strength's)
    void rumble_off(bool keep_preview = false);
    // A steering wheel's motor at a place: a constant force, -1 (to the left) to 1 (to the
    // right), 0 off, scaled by the rumble strength. False if the controller there is no wheel
    // with force feedback (the caller rumbles instead); its force is then left off.
    bool wheel_force(int place, float level);
    // Show a frame of RGBA8 pixels, at `aspect` (displayed width / height);
    // `lines`: the console picture's height in its own pixels (whole
    // multiples and the CRT's raster go by it). Black around it.
    // False when the frame could not be presented or drawn headless.
    bool present(uint32_t width, uint32_t height, const uint8_t* rgba, float aspect, uint32_t lines);
    // Show an image drawn on this display's GPU (in TRANSFER_SRC_OPTIMAL
    // layout, with sampled usage and a colour view, its work submitted to the
    // same queue before this call), the same way. It's left as it was given.
    // The display keeps the handles for present_again and capture: the image
    // must stay alive, in that layout, until the next present or present_image.
    bool present_image(VkImage image, VkImageView view, uint32_t width, uint32_t height, float aspect, uint32_t lines);
    // Show the last picture again (for a menu over a paused game). Not
    // counted in frame_times().
    void present_again();
    // The intervals between new pictures presented (present and
    // present_image), over the last 20 s (frame_times.hpp).
    const FrameTimes& frame_times() const;
    // Fullscreen's mode, when it isn't the desktop's (or why it couldn't be
    // even): for the log. Empty otherwise.
    const std::string& mode_note() const;
    // The game's own field rate (59.94, or 50 on a European disc): fullscreen's mode is chosen for it. True where that
    // chose anew just now.
    bool set_field_rate(double hz);
    // Since the last call: frames presented and the time spent waiting to
    // present them (for the previous one to reach the screen, and for a
    // swapchain image): with vsync, mostly the wait for the display.
    struct PresentStats {
        uint32_t presents = 0;
        double wait_ms = 0;  // in all
    };
    PresentStats take_present_stats();
    Gpu& gpu();
    // The program's pipeline cache (the renderer's, kept on disk), for the window's own pipelines made from
    // now on: some phones' drivers keep none themselves and compiled SMAA's and FSR's again at every start.
    // Null again before the cache is destroyed.
    void set_pipeline_cache(VkPipelineCache cache);
    VkPipelineCache pipeline_cache() const;
    // The time (steady_clock's) of one of the display's vblanks, and the time between two, as the pictures shown
    // tell it; false while they don't. For the systems with no clock of their own for it.
    bool seen_vblank(uint64_t& vblank_ns, uint64_t& period_ns) const;
    // After host::DeviceLost: a new graphics device, and all the display draws with made again on it. The window, the
    // controllers and the input stay. Everything others made on gpu() must have been destroyed before; gpu() is the new
    // device's then (the same object), the overlay is gone, and the pipeline cache is to be set again. Nothing has been
    // shown yet, as after the start. Ends the program with the reason where there is no device to be had.
    void renew_device();
    // Before renew_device, where the driver may be away for longer (being updated): lets go of the device and waits until a
    // card can be drawn with again. The window stays, answers, and can be closed. `step` is run some hundred times a second,
    // with how often no card was there yet, and ends the wait by giving false. Without a window, which nobody could close, 90
    // seconds at most.
    enum class CardWait { Back, Closed, None };
    CardWait wait_for_card(const std::function<bool(unsigned none_yet)>& step);
    // How long the GPU spent on each pass of the last picture presented, in milliseconds, while measured (waits for the
    // picture; none where the device can't tell). For the bench and for reports.
    struct PassTime {
        const char* what;
        double ms;
    };
    void measure_passes(bool on);
    std::vector<PassTime> pass_times();
    // The window has another surface to draw on (Android, back in front): said by the app itself, from any thread, and taken
    // up by the next picture. SDL's own events leave a quick way out and back unsaid.
    static void surface_renewed();
    // (Tests.) The next `n` swapchains are refused, as a driver does while another program has the screen.
    void refuse_swapchains_for_test(int n);
    // (Tests.) The next `n` surfaces made anew for the window are lost again at once.
    void lose_surfaces_for_test(int n);
    // (Tests.) The next `acquires` images of the window's and then `presents` presents answer with an error that isn't the surface's.
    void refuse_pictures_for_test(int acquires, int presents);
    // Headless: the last frame presented, as RGBA8 at the target's size.
    std::vector<uint8_t> read_back();
    // The last picture as it is shown (through the settings' passes and look,
    // without what's drawn over it), as RGBA8 at the window's size (headless:
    // the target's). A nonzero pixel limit reduces the capture while retaining
    // the window's proportions. A missing picture has zero dimensions. A
    // readback allocation failure returns empty pixels with the requested size.
    // `with_overlay`: with what is drawn over it, where nothing is reduced.
    std::vector<uint8_t> capture(uint32_t& width, uint32_t& height, uint32_t max_pixels = 0, bool with_overlay = false);
    const std::string& device_name() const;
    // FSR 1 needs compute shaders on the queue that draws.
    bool fsr_available() const;

    // The picture's settings, from the next present.
    void set_picture(const Picture& p);
    const Picture& picture() const;
    bool fullscreen() const;
    // The window as it is now, for the next start: false (nothing set) without a window, in full
    // screen or minimized (then its size isn't the one to keep).
    bool window_geometry(int& x, int& y, uint32_t& width, uint32_t& height, bool& maximized) const;
    bool set_fullscreen(bool on);
    // The window went into or out of full screen since the last call (F11, Alt+Enter, the menu,
    // the window manager), so the setting can follow it.
    bool take_fullscreen_changed();
    // The displays connected, by name, and moving the window to one (empty: the main one).
    std::vector<std::string> monitors() const;
    bool move_to(const std::string& monitor);

    // For a UI drawn over the picture: the SDL window (SDL_Window*), the
    // window images' format and count. Null and 0 when headless.
    void* sdl_window() const;
    VkFormat swap_format() const;
    uint32_t swap_image_count() const;
    // Called with every SDL event (an SDL_Event*) before the display's own
    // handling; true: taken, the display ignores it.
    void set_event_hook(std::function<bool(const void* sdl_event)> hook);
    // Called while the window is being moved or resized where the system holds the message pump
    // meanwhile (Windows: poll doesn't return until the mouse is let go), about every 10 ms, to
    // keep drawing and presenting then. Never re-entered.
    void set_live_resize(std::function<void()> step);
    // Called inside each present's drawing (dynamic rendering into the window
    // image, after the picture), to draw over it.
    void set_overlay(std::function<void(VkCommandBuffer)> overlay);

private:
    bool fullscreen_on(bool on, uint32_t display);  // (set_fullscreen and move_to: the mode chosen on that display)
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Before SDL starts (the display does this with the program's folder): a gamecontrollerdb.txt in
// `folder` (a UTF-8 path ending in its separator, as SDL_GetBasePath gives) is read as SDL starts.
// Its lines (SDL_GameControllerDB's, or a mapping tool's) give controllers SDL has no layout for
// one, so they can play. SDL_GAMECONTROLLERCONFIG_FILE in the environment, if set, wins. True
// when the local file exists and is accepted, or the player's environment overrides it.
bool use_controller_db(const char* folder);

// The window's pixel format, of those its surface offers: one that stores the picture's values as they
// are (UNORM: the picture is gamma-encoded already, and an _SRGB format would encode it again) in
// sRGB's colour space; 8 bits a channel where offered, else 10 or 16 (a display offering only those);
// failing those, the first in sRGB's colour space, else the first. UNDEFINED if none is offered.
VkSurfaceFormatKHR choose_surface_format(const std::vector<VkSurfaceFormatKHR>& formats);

// How pictures are presented: vsync, in turn (FIFO); without it, at once: mailbox, or immediate where
// the display follows the pictures (variable refresh), else what there is.
VkPresentModeKHR present_mode(const std::vector<VkPresentModeKHR>& modes, bool vsync, bool variable_refresh);

// A window of `width` x `height` made to fit a display with `free_w` x `free_h` free, its shape kept: at
// most `share` of that. As given where it fits, or where what is free isn't known (0).
struct WindowSize {
    uint32_t width = 0, height = 0;
};
WindowSize fit_window(uint32_t width, uint32_t height, int free_w, int free_h, double share);

// The window's surface lost again and again, counted by time: the first five are made again at once, the
// later ones a tenth of a second apart, for half a minute in all without a picture shown between.
class SurfaceTries {
public:
    enum class Next { again, wait, give_up };
    Next lost(std::chrono::steady_clock::time_point now);
    void shown() { count_ = 0; }
    unsigned count() const { return count_; }

private:
    unsigned count_ = 0;
    std::chrono::steady_clock::time_point since_{}, last_{};
};

// Controllers that are connected but that this user may not read (Linux without the udev rules), by name.
std::vector<std::string> refused_pads();

// A controller's key (controllers() and the settings' choice), from `family` (its kind and serial,
// or its name where it has none) and a number telling identical ones apart: the number it had when
// last opened at the same SDL path (`path`: its USB port, where SDL gives one) if none of those
// `open` has it; else, where only one of its family is remembered and it is free, that one's number
// (the same controller on another port); else the lowest free (one without a serial, or among several
// remembered, skipping the remembered numbers). So two identical controllers without serials, unplugged
// and plugged in again in the other order, keep their places. `last_paths`: each key's path when last opened.
std::string controller_key(const std::string& family, const char* path, const std::vector<std::string>& open,
                           const std::map<std::string, std::string>& last_paths);

}  // namespace qilin::host
