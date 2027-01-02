// The settings file: mkdd.ini in the game's data folder (host/paths.hpp),
// as the other Qilin recomps keep theirs: [display], [sound], [controls],
// [player1] to [player4] and [console] sections, written with every key and
// its comments the first time the game runs. The settings menu (F1 or Esc in
// the game) changes them and saves them back; the file can be edited by hand
// too. A line that can't be read isn't silently ignored: it goes back to its
// default, is named in the log and on screen, and the file as it was is kept
// beside it as mkdd.ini.bad (load_settings). A file that can't be read at all
// leaves the defaults in play, and the menu's changes aren't saved over it.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>
#include <memory>
#include <filesystem>
#include <string>
#include <vector>

#include "qilin/host/audio.hpp"
#include "qilin/host/picture.hpp"

namespace mkdd {

inline constexpr unsigned kPlayers = 4;  // the GameCube's controller ports

// The GameCube controller's controls, in the menu's order. L and R are the
// analogue triggers (with the click at their end); the stick and C-stick
// directions are analogue too. A key or a button on one presses it fully.
enum Control : unsigned {
    kCtlA, kCtlB, kCtlX, kCtlY, kCtlZ, kCtlL, kCtlR, kCtlStart,
    kCtlUp, kCtlDown, kCtlLeft, kCtlRight,                      // the D-pad
    kCtlStickUp, kCtlStickDown, kCtlStickLeft, kCtlStickRight,  // the main stick
    kCtlCUp, kCtlCDown, kCtlCLeft, kCtlCRight,                  // the C-stick
    kCtlGentle,                                                 // not one of them: held, the main stick goes half as far
    kControlCount
};
const char* control_name(Control c);   // as the file names it: "stick_up"
const char* control_label(Control c);  // as the menu shows it: "Stick up"

// One input that presses a control.
struct Binding {
    enum Kind { kPad, kKey, kMouse } kind = kPad;
    uint32_t pad = 0;  // kPad: a qilin::host::PadButton bit (a button, a trigger or a stick's direction)
    std::string key;   // kKey: the key's name, as SDL names keys ("X", "Space", "Left")
    bool operator==(const Binding& o) const { return kind == o.kind && pad == o.pad && key == o.key; }
};
// As the file writes it ("pad:A", "key:Space", "mouse"), and as the menu
// shows it ("Pad A", "Space", "Mouse").
std::string binding_text(const Binding& b);
std::string binding_label(const Binding& b);
// What is printed on a pad's input, by the pad's make: a player with a DualSense looks for Cross, not "Pad A".
enum class PadStyle { xbox, playstation, nintendo, gamecube };
const char* pad_label(uint32_t bit, PadStyle style);
// The pad inputs that can be bound, by the file's names.
const char* pad_button_name(uint32_t bit);  // null if it isn't one
// Keys kept for the program: Escape and F1 (the menu), F3 (frame times), F9
// (a capture for a report), F11 (full screen).
bool key_reserved(const std::string& name);

// What a key or any controller's input may do for the program itself, beside the console's reset and the mute.
enum Hotkey : unsigned { kHotMenu, kHotScreenshot, kHotFrameTimes, kHotQuieter, kHotLouder, kHotOriginal, kHotHud, kHotkeyCount };
const char* hotkey_name(unsigned h);   // in the file
const char* hotkey_label(unsigned h);  // in the menu

// One controller port.
struct Player {
    // The controller that plays it: empty, automatic (the controllers in the
    // order each first had a button pressed); a device's identity, that one;
    // "none", no controller (the port's keys still play it).
    std::string controller;
    bool rumble = true;
    unsigned rumble_strength = 100;  // percent, of Settings::rumble_strength
    unsigned more_dead_zone = 0;     // percent more than Settings::stick_deadzone, 0-40: a worn stick that doesn't come back to its centre
    // What the port holds: a standard controller, or the Logitech Speed Force steering wheel
    // (pad.cpp: the game's own wheel support, its force feedback as the controller's rumble). The
    // wheel is played with the same controls: the stick's left and right steer, A and B are the
    // gas and brake pedals, L and R the paddles.
    bool wheel = false;
    // The D-pad steers in place of its own buttons (an arcade stick's or a stickless pad's always does).
    bool dpad_steers = false;
    // In a race the kart accelerates by itself (B brakes), and tilting the controller steers (driving.hpp).
    bool accelerates = false, tilt_steers = false;
    std::vector<Binding> controls[kControlCount];
};

// Frames a second: the game's own 59.94 (each frame shown as it comes), the
// display's refresh rate, or as many as the computer draws. Above the game's
// own they are pictures drawn between its frames (interp.hpp,
// docs/graphics.md). (Older files' "60" was the same as original for this
// game and still reads as it.)
// custom: a number of the player's own, Settings::frame_rate_hz (the file's frame_rate = 144).
enum class FrameRate : uint8_t { original, display, unlimited, custom };
inline constexpr unsigned kFrameRateLeast = 31, kFrameRateMost = 1000;  // custom's range
inline constexpr unsigned kStickRangeLeast = 50;                         // percent (Settings::stick_range)
inline constexpr unsigned kMenuScaleLeast = 75, kMenuScaleMost = 200;   // percent (Settings::menu_scale)
// AMD FSR 3 (docs/graphics.md, "FSR 3"): off; native, temporal anti-aliasing of the 3D scene at the
// render resolution; quality, balanced and performance, the scene drawn 1.5, 1.7 or 2 times
// smaller and upscaled to it.
enum class Fsr3 : uint8_t { off, native, quality, balanced, performance };
// The HUD where the picture is wider than 4:3: at the screen's edges, in the
// middle 4:3, or stretched with the picture.
enum class Hud : uint8_t { edges, middle, stretched };
// The HUD's place on the screen: as the game puts it, or moved in from the
// screen's edges by Settings::hud_inset_x and hud_inset_y (hud.hpp's insets).
enum class HudPlacement : uint8_t { original, custom };
// A low-end GPU (phone.hpp): the wide picture's doubled columns and the pictures between frames
// given up from the start, each taken back when the GPU's times show room (gpu_load.hpp). auto: on
// Android for the GPUs and memory phone.hpp names, never elsewhere.
enum class LowEndGpu : uint8_t { automatic, on, off };
inline constexpr unsigned kHudInsetMost = 25;  // percent of the picture's width or height
inline constexpr unsigned kHudSizeLeast = 50;  // percent (Settings::hud_size)
inline constexpr unsigned kCameraViewLeast = 80, kCameraViewMost = 150;  // percent (Settings::camera_view)
enum class Speedometer : uint8_t { off, kmh, mph };
inline constexpr unsigned kKeyRampMost = 400, kTiltLeast = 10, kTiltMost = 60;

// Settings::window_x and window_y for a window centred on its display.
inline constexpr int kWindowCentered = -32768;

enum class TouchControls { automatic, on, off };

struct Settings {
    // [display]
    std::shared_ptr<const Settings> enhanced_display;  // set only during Original comparison
    bool fullscreen = false;          // borderless, at the desktop's mode (F11 or Alt+Enter switch it)
    std::string monitor;              // the display's name (empty: the main one)
    // The picture's shape, width:height: 4:3 the original, wider ones show more
    // at the sides (up to 4:1); 0:0 is "auto", the screen's own shape. Wider
    // than 4:3 needs the game patched (enhance.hpp): until then it's 4:3.
    unsigned aspect_w = 0, aspect_h = 0;
    Hud hud = Hud::edges;
    // custom: the HUD's parts at the sides moved in by hud_inset_x percent of the picture's width,
    // and those also at the top or bottom by hud_inset_y percent of its height (0-25 each); the
    // middle stays where it is. In play only.
    HudPlacement hud_placement = HudPlacement::original;
    unsigned hud_inset_x = 0, hud_inset_y = 0;
    unsigned hud_size = 100;          // percent of the game's own, for the parts at the sides, in play (hud.hpp's set_size)
    bool hud_hidden = false;          // ... and those not drawn while a race is driven (set_hidden)
    Speedometer speedometer = Speedometer::off;  // each view's kart's speed at its lower edge (race_readouts.hpp)
    bool show_inputs = false;         // ... and what its player presses
    unsigned camera_view = 100;       // percent: how much more or less a race's cameras take in (enhance.hpp's set_camera_view)
    bool whole_karts = false;         // every kart with its near model however far off (enhance.hpp's set_whole_karts)
    bool soft_bars = false;           // the window's bare parts beside a picture: itself out of focus, not black (host::Picture)
    qilin::host::Scaling scaling = qilin::host::Scaling::fit;
    bool smooth = true;               // bilinear; off: nearest pixel
    bool smaa = false;                // SMAA 1x anti-aliasing
    bool fsr = false;                 // AMD FSR 1 where the picture is shown larger than it's drawn
    unsigned sharpness = 80;          // FSR's sharpening, 0-100 (FSR 1's and FSR 3's)
    Fsr3 fsr3 = Fsr3::off;            // AMD FSR 3 on the 3D scene (fsr3_in_effect: only at a render resolution high enough)
    bool fsr3_frame_generation = false;  // with FSR 3: a frame made between each two (a display of 120 Hz or more)
    qilin::host::Look look = qilin::host::Look::plain;
    unsigned scanlines = 60;          // CRT: the gaps between raster lines, 0-100 (percent dark)
    unsigned mask = 30;               // CRT: the phosphor stripes, 0-100
    // The picture's colours in percent, 100 the game's own: brightness and contrast 50-150, gamma 50-200 (above 100
    // lighter middle tones, black and white kept), saturation 0-200.
    unsigned brightness = 100, contrast = 100, gamma = 100, saturation = 100;
    // For players who see some colours alike: 0 off, 1 red-weak (protan), 2 green-weak (deutan), 3 blue-weak (tritan);
    // and how strongly, 0-100.
    unsigned colour_aid = 0, colour_aid_strength = 100;
    unsigned scale = 0;               // render_resolution: 1-8x the console's 640x480; 0: auto (follows the window's size, main.cpp)
    unsigned anisotropy = 1;          // texture filtering: 1 (the console's), 2, 4, 8 or 16
    unsigned msaa = 1;                // multisampling, samples a pixel: 1 (off, the console's), 2, 4 or 8
    unsigned draw_distance = 1;     // race camera visibility multiplier
    LowEndGpu low_end_gpu = LowEndGpu::automatic;
    // Where the GPU can't draw the game's sixty pictures a second: some left out, and the game at its own speed
    // (picture_skip.hpp); false: every one drawn, and the game slower.
    bool keep_speed = true;
    int lod_bias = 0;                 // texture_lod_bias in quarters (-8 to 8: -2 to +2), added to each mipmapped texture's own
    bool true_color = true;           // 24-bit colour; false: the console's 18 bits, dithered (Original comparison)
    bool vsync = true;                // at the display's refresh (no tearing); off: the lowest latency
    FrameRate frame_rate = FrameRate::display;
    unsigned frame_rate_hz = 120;     // custom: pictures a second, kFrameRateLeast-kFrameRateMost
    std::string menu_language = "auto";  // the menu's: auto (the system's) or one of menu_text.hpp's
    unsigned menu_scale = 100;        // the settings menu's and the overlay's size, in percent of the usual
    bool low_latency = true;          // with vsync: at most one frame waiting for the display
    std::string gpu;                  // the graphics device's name (empty: the best one)
    bool overlay_short = false;       // ... only its first line: the frame rate
    bool performance_overlay = false; // frame rate, 1% and 0.1% lows and frame times in a corner (F3 switches it)
    bool match_refresh = true;        // fullscreen: a refresh that's a multiple of 60 Hz when the desktop's isn't
    bool variable_refresh = false;    // a G-Sync/FreeSync/VRR display: no mode switch, no locking to the refresh
    bool texture_dump = false;        // texture packs: every texture the game draws saved to textures/dump in the data folder
    bool texture_load = true;         // ... the replacements in textures/load drawn in their place
    // The window as last left (not in full screen): size (0: 960x720), place (kWindowCentered:
    // centred on its display) and whether it's maximized.
    unsigned window_width = 0, window_height = 0;
    int window_x = kWindowCentered, window_y = kWindowCentered;
    bool window_maximized = false;
#if defined(__ANDROID__)
    bool pause_unfocused = true;      // the game paused while another app has the focus (split screen, the notifications, a call's screen)
#else
    bool pause_unfocused = false;     // the game paused while another window has the focus
#endif
    bool pause_asleep = true;         // the settings menu opened over it when the computer has slept
    // [sound]
    unsigned volume = 100;            // 0-100
    unsigned music_volume = 100, effects_volume = 100, voices_volume = 100;  // 0-100 of the game's own mix (sound_mix.hpp)
    bool muted = false;               // no sound at all, whatever the volume
    bool mute_unfocused = false;
    bool mono = false;                // both sides alike (one earbud, hearing on one side)
    int balance = 0;                  // -100 (left only) to 100 (right only)
    bool night = false;               // loud moments quieter, quiet ones louder
    qilin::host::SoundOutput sound_output = qilin::host::SoundOutput::stereo;
    std::string sound_device;         // the playback device by its name; empty: the system's default
    unsigned sound_latency_ms = qilin::host::AudioOut::kDefaultLatencyMs;  // queued ahead of the device, 10-200 (raised to what it can be kept fed with)
    // [controls]
    unsigned stick_deadzone = 15;     // both sticks: this much of their travel from the centre reads as the centre, 0-50
    unsigned stick_threshold = 50;    // a stick's direction bound to a button presses it past this, 5-95
    unsigned trigger_threshold = 50;  // L and R click (their digital press) past this much of a trigger's travel, 5-95
    unsigned rumble_strength = 100;   // 0-100
    unsigned stick_range = 100;       // percent of a stick's travel that counts as all the way (a worn one doesn't get to its edge)
    unsigned stick_curve = 0;         // 0-100: how much gentler a stick is near its middle (host::stick_curve)
    unsigned key_ramp_ms = 0;         // a key or the D-pad steers all the way after this long in a race, 0 (at once)-400 (driving.hpp)
    unsigned tilt_full = 35;          // degrees a controller is tilted to steer all the way, 10-60 (Player::tilt_steers)
    std::vector<Binding> hotkeys[kHotkeyCount];  // everybody's, as reset and mute; none by default
    bool phone_rumble = false;        // Android: the first player's rumble on the phone itself while playing by touch
    // The console's reset button, held while one of these is (a pad's input on any controller).
    // None by default: a stray press throws away the race or cup being played.
    std::vector<Binding> reset;
    std::vector<Binding> mute;        // the sound off and on again, at each press (any controller's; none by default)
    bool pause_on_disconnect = false; // the settings menu opened when a controller being played with goes
    // Touch controls drawn over the game, for the first player (the Android app has its own, and its own settings).
    TouchControls touch = TouchControls::automatic;  // automatic: on an iPad or iPhone without a controller
    unsigned touch_size = 100, touch_opacity = 60;   // percent
    std::string touch_places;                        // moved controls, "Drift=0.9000,0.8000;" (touch_layout.hpp)
    Player players[kPlayers];         // [player1] to [player4]
    // [console]: what the game reads as the GameCube's own settings (its SRAM). The os layer
    // answers OSGetLanguage, OSGetSoundMode, OSGetProgressiveMode and OSGetEuRgb60Mode from these;
    // component_cable is the console's hardware, not SRAM (VIGetDTVStatus).
    // OS_LANG_*: 0 English (the only one the USA disc has, files/MRAM_Locale/English), 1 German,
    // 2 French, 3 Spanish, 4 Italian (the European disc's five). One file for every release: a
    // language the disc hasn't reads as its own default, English (os.cpp's set_console).
    unsigned language = 0;
    unsigned sound = 1;               // OSGetSoundMode: 0 mono, 1 stereo
    bool progressive = true;          // OSGetProgressiveMode: 480p rather than 480i (the game saves its own choice here)
    bool component_cable = true;      // VIGetDTVStatus: the game offers progressive scan only with one
    unsigned disc_speed = 1;          // the drive's speed against the console's: 1, 2, 4, 8; 0: no loading time but this computer's own ("disc_speed")
    bool eu_rgb60 = false;            // OSGetEuRgb60Mode ("pal60"): the European disc's 60 Hz (EuRGB60) rather than 50; the game saves its own choice here
    bool skip_opening = false;        // the opening film passed by, straight to the title (driving.hpp)
    bool lap_times = false;           // each lap's time told against the best on that course (lap_book.hpp)
    bool mods = true;                 // the mods folder's files in place of the disc's (boot.hpp's use_own_files), from the next start
    // [network]: LAN play through the Broadband Adapter (eth.hpp, lan.hpp), from the next start.
    bool lan = false;                 // the adapter fitted in serial port 1 (the game then offers LAN play)
    unsigned lan_port = 26510;        // the UDP port every copy of the game uses, 1024-65535
    bool lan_multicast = true;        // reach the copies on this computer and its local network
    std::string lan_peers;            // and these computers: names or addresses, each with an optional :port

    // Session state, never written to the INI. A failed recovery must not
    // let a later menu save or autosave discard the original file.
    bool save_allowed = true;
    bool first_start = false;         // this run made the settings file
};

Settings default_settings();
// One player's controls back to the defaults (docs/runtime.md): the pad's for
// every player, the keyboard's for the first.
void default_controls(Settings& s, unsigned player);
// `to`'s controller inputs made those of `from`, its keys and mouse kept, and the D-pad's use.
void copy_buttons(Settings& s, unsigned from, unsigned to);
// Whether the picture may have that shape: from 4:3 to 4:1.
constexpr bool good_aspect(int w, int h) { return w > 0 && h > 0 && w < 10000 && h < 10000 && w * 3 >= h * 4 && w <= h * 4; }
void set_original_display(Settings& s, bool original);
// The menu's presets: low_end the console's own picture (1x, its shape and frame rate, 24-bit colour), balanced the
// screen's shape and the display's frame rate at 2x, 4x filtering and 2x MSAA, desktop a desktop GPU's (the window's
// resolution, 16x filtering, 4x MSAA, the shape and frame rate as balanced).
enum class Preset { low_end, balanced, desktop };
void apply_preset(Settings& s, Preset preset);
// The least time from a press to the picture that shows it; how the picture looks stays.
void least_delay(Settings& s);
// Every setting of the picture itself back to its default; the window, the display and its refresh, the
// graphics device, the overlay and the texture packs stay.
void picture_defaults(Settings& s);
// The picture as the display takes it.
qilin::host::Picture picture_of(const Settings& s);
// Whether this build's display has the colour controls (brightness and the rest).
bool picture_has_colours();
// The shape asked for: width over height, or `screen` (the screen's own, at
// least 4:3) for auto.
float aspect_ratio(const Settings& s, float screen);
// The HUD's insets across and down as fractions of the picture (hud.hpp's
// set_insets): 0, 0 for the original placement.
void hud_insets(const Settings& s, float& across, float& down);
// Whether the low-end GPU's start is in effect: the setting, with auto's answer for this device.
inline bool low_end_in_effect(const Settings& s, bool automatic) {
    return s.low_end_gpu == LowEndGpu::on || (s.low_end_gpu == LowEndGpu::automatic && automatic);
}
// Whether a phone's 120 Hz screen is asked to run at that for the game's own 60 frames a second: each is seen up to
// 8 ms sooner, but the screen is put together twice as often, which a low-end GPU needs for the game (#8).
inline bool quick_screen(const Settings& s, bool automatic) { return s.low_latency && !low_end_in_effect(s, automatic); }
// The render resolution for a window `height_pixels` high: the setting, or
// for auto the smallest whole multiple whose 480 lines fill it (1-8).
unsigned render_scale(const Settings& s, int height_pixels);
// FSR 3's ratio, the render resolution over the scene's: 0 (off), 1 (native), 1.5, 1.7 or 2.
float fsr3_ratio(Fsr3 mode);
// The render resolution an FSR 3 mode needs (the console's is 1): the scene FSR 3 is given must
// have at least twice the console's lines, so native needs 2x, quality 3x, balanced and
// performance 4x.
unsigned fsr3_min_scale(Fsr3 mode);
// The FSR 3 mode in effect at render resolution `scale`: the chosen one, or off below its
// minimum (the anti-aliasing chosen besides, MSAA, is used then); off too on a device that can't have it (`refused`).
Fsr3 fsr3_in_effect(const Settings& s, unsigned scale, bool refused = false);

// Read settings from text. On a problem: false, with `error` saying what
// and where ("line 12: ...").
bool parse_settings(const std::string& text, Settings& out, std::string& error);
// The same, reading on past problems: each bad line said in `errors` and left
// out (its setting stays the default), every good one kept.
Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors);

// The file's text for the given settings, with comments explaining each part.
std::string settings_text(const Settings& s);
// The settings that aren't the defaults, for the log and a report: "display.vsync = false, ...", or
// "none". Names of devices, controllers and computers are only said to be set.
std::string changed_settings(const Settings& s);
// Whether `chosen` holds something the running game, started with `started`, only takes at its next start (its language,
// the component cable, LAN play). Not what the game itself writes back: that is in use already.
bool waits_for_start(const Settings& chosen, const Settings& started);

// mkdd.ini in `folder`: read it, or write the defaults there if it's
// missing. Lines that don't read are left at their defaults: the file as it
// was is archived under mkdd.ini.bad before writing the repair. A torn or
// emptied file is archived under mkdd.ini.damaged before restoring the last
// good copy. An unreadable file stays in place with saving disabled for the
// session. The last good copy is used if available, or the defaults otherwise.
// Problems are reported in the log and in `problems` for the menu.
Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems = nullptr);
// Save atomically and update the last good copy. Identical live text needs no rewrite.
// External edits are archived under mkdd.ini.edited before replacing them, with numbered names for
// successive versions. A settings symlink is written where it points. On failure, `why` receives the reason.
bool save_settings(const std::filesystem::path& folder, const Settings& s, std::string* why = nullptr);
// The same on the file thread (qilin/host/file_worker.hpp), for a save asked for in play (F3, F11,
// closing the menu, the game's own console settings): a copy of `s` now; of several waiting, only
// the newest is written. A failure is logged and said on screen (the worker's notes, shown by the
// menu); with saving off this run it is only logged, as before.
void save_settings_later(const std::filesystem::path& folder, const Settings& s);
// Waits for those, then saves here: for a caller that must know the file was written (a restart).
bool save_settings_after_others(const std::filesystem::path& folder, const Settings& s, std::string* why = nullptr);
std::filesystem::path settings_file(const std::filesystem::path& folder);

}  // namespace mkdd
