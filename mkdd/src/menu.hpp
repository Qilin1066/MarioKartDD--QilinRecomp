// The settings menu over the game, as the other Qilin recomps have it: F1 or
// Escape (a controller: Back and Start together) open and close it. It has
// Controls, Display and Game pages; while it's open the game is paused
// (os.hpp), and closing it saves the settings. A hint says how to open it
// for the first seconds of a run.
//
// Controls are set by pressing them: Add on a control's row, then the key,
// the pad's button, stick or trigger, or a click. The picture's settings show
// at once (Look at the picture hides the menu until any key or button; the
// render resolution once the menu is closed); the graphics device and the
// sound's output wait for the next start. What needs the game itself patched (enhance.hpp) is shown
// disabled, with what it's waiting for.
//
// F3 switches the frame times, top left. F9 captures the next frames shown
// for a report: the pictures as PNG, the log and the settings, in one tar in
// the data folder's captures/. F12 saves the picture as shown, a PNG in the
// data folder's screenshots/ (unless F12 is bound to a control).
//
// Dear ImGui (MIT) with its SDL3 backend for input and its Vulkan backend
// drawing over the picture (display.hpp's overlay). Everything here runs on
// the main thread. Runtime code: no std::format.
#pragma once

#include "qilin/host/menu_shortcut.hpp"
#include "qilin/host/menu_preview_input.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "qilin/host/capture.hpp"
#include "qilin/host/display.hpp"
#include "banner.hpp"
#include "lap_book.hpp"
#include "settings.hpp"
#include "touch_layout.hpp"
#include "card.hpp"
#include "save_history.hpp"

struct ImVec2;

namespace mkdd {

// The language of the settings' menu_language: that one, or for "auto" the first of the system's that there are texts in.
void speak_for(const std::string& menu_language);

class Menu {
public:
    // Without a window there is no menu (ok() is false); the game runs as before.
    Menu(qilin::host::Display& display, Settings& settings, std::filesystem::path folder, std::filesystem::path log_file = {});
    ~Menu();
    // The display's graphics device is lost (device_loss.hpp): what the menu draws with is given back, before the
    // device goes; and made again on the new one. The menu's place, open or not, stays.
    void device_lost();
    void device_renewed();
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    // A display scale instead of the window's own (0: that one): how a phone's or a 4K screen looks, for menu_view.
    static inline float forced_scale = 0.0f;

    bool ok() const { return ok_; }
    // Open and showing: the main loop shows the paused picture under it
    // (present_again) and gives the game no input.
    bool is_open() const { return open_; }
    bool is_active() const { return open_ || opening_; }
    // Open, with nothing new to show since the last present: tick() kept its drawing, as nobody has
    // touched anything for a while. The main loop then waits for an event instead of presenting.
    bool resting() const { return open_ && !built_; }
    // Open and untouched for a good while: the sound device, playing silence, may stop until it is touched again.
    bool left_alone() const;
    void request_toggle() { if (ok_) toggle(); }
    // Once per pass of the main loop, after the display's poll: opens once
    // the game has parked, builds the menu's (or the hint's) drawing.
    void tick();
    // After each new picture the main loop presents: a capture takes it.
    void frame_shown();
    bool quit_requested() const { return quit_; }
    // The settings saved and the menu closed at once (the window closed with the menu open).
    void close_now() { if (ok_ && (open_ || opening_)) close(); }
    // The settings saved with the menu left open (the app sent to the background).
    void save_now() { if (ok_ && open_) save(); }
    // Something the player should know (mkdd.ini had mistakes, say): shown at the bottom for a while.
    void notify(const std::string& text, uint64_t ms = 20000);
    void lap(const laps::Event& e);  // a lap or a race finished: kept, and said if that is wanted
    // Why the game stands still, on the picture beside that until the next call; "": it goes on.
    void pause_note(const std::string& why);
    // Whether the controls changed since the last call (the main loop's
    // table of them is rebuilt).
    bool take_controls_changed();
    // Whether Reload was pressed under texture packs since the last call (the load folder read again).
    bool take_reload_textures();
    // The render resolution the game is drawn at now (the main loop changes it to follow the settings).
    void set_running_scale(unsigned scale) { running_scale_ = scale; }
    // Lines under the frame-time graph (where the time goes), from the main loop.
    void set_frame_details(std::vector<std::string> lines) { frame_details_ = std::move(lines), built_ms_ = 0; }
    // What the GPU's load has given up for now (gpu_load.hpp), said beside the settings concerned.
    // `low_end`: from the start, for a low-end GPU (low_end_gpu), rather than for a GPU seen not keeping up.
    void set_given_up(bool between, bool columns, bool scale, bool low_end) {
        between_off_ = between, columns_off_ = columns, scale_down_ = scale, low_end_ = low_end;
    }
    // What plays the game's sound now (the main loop's word): nothing, the device chosen, or the system's default in its place.
    enum class SoundFrom : uint8_t { unknown, none, chosen, standing_in };
    void set_sound_from(SoundFrom from) { sound_from_ = from; }
    // What low_end_gpu = auto makes of this device (main.cpp, phone.hpp).
    void set_low_end_auto(bool low_end) { low_end_auto_ = low_end; }
    bool frame_times_shown() const;
    // What the player's own keys and buttons do (settings.hpp's Hotkey), with the menu closed.
    void toggle_frame_times();
    void request_screenshot() { if (ok_) take_screenshot(); }
    void hotkey(unsigned which);  // one of them pressed (hotkeys.hpp)
    void notify_volume(unsigned percent);
    void notify_battery(unsigned player, int percent);  // a controller's, nearly empty

    // What the game may see of a controller's buttons (host's PadButton bits; `controller` is SDL's id): Back
    // and Start held back while they may be the menu's shortcut (menu_shortcut.hpp).
    uint32_t game_pad_buttons(uint32_t controller, uint32_t buttons);

    void finish_pending_capture();

private:
    qilin::MenuShortcut menu_shortcut_;
    qilin::MenuPreviewInput preview_input_;
    bool handle(const void* sdl_event);
    void toggle();
    // The menu is worked with fingers: a phone's or an iPad's, or wherever the touch controls are on.
    bool fingers() const {
#if defined(QILIN_ANDROID) || defined(QILIN_IOS)
        return true;
#else
        return touch_shown_;
#endif
    }
    friend struct MenuProbe;  // (mkdd/tests/menu_view.cpp)
    int turn_to_ = -1;        // the page to show next (MenuProbe)
    void close();
    void save();
    void speak_settings();
    void restart_game();
    void restart_when_saved();
    void restart_now();
    void draw_menu();
    void cards_section();
    void cards_section_defaults();
    void quit_popup();
    void controls_page();
    void display_page();
    void game_page();
    bool save_and_restart(std::string& note);
    void restore_question();
    bool drop_save(const char* path);
    void draw_hint();
    void draw_page_note(const ImVec2& at, const ImVec2& size);
    // Touch controls over the game (touch_layout.hpp): the fingers' events, whether they are shown now, their
    // drawing, and the page that moves them.
    int own_shape_[2] = {16, 9};  // the aspect ratio being typed
    bool finger(const void* sdl_event);
    void follow_touch();
    void lay_out_touch();
    void draw_touch(bool whole);
    void draw_arranging();
    void touch_section();
    void scroll_by_finger();
    void live_input();
    bool testing_ = false;         // the controller test is open: its buttons do nothing in the menu
    uint64_t test_end_since_ = 0;  // since when its B is held, which ends it
    uint32_t test_end_pad_ = 0;
    void draw_frame_times();
    bool race_readouts_shown() const;
    void draw_race_readouts();
    void begin_capture(int control);
    void end_capture(uint32_t release_buttons);
    bool capture_ready();
    uint32_t capture_buttons() const;
    void bind(const Binding& b);
    bool take_capture_frame();
    enum class CaptureEnd { complete, closing, settings_open, stalled, unreadable, graphics_lost };
    void finish_capture(CaptureEnd ended = CaptureEnd::complete);
    void take_screenshot();
    std::string report_details() const;

    qilin::host::Display& display_;
    Settings& s_;
    std::filesystem::path folder_;
    std::filesystem::path log_file_;
    bool start_vulkan();
    bool ok_ = false, opening_ = false, open_ = false, quit_ = false, close_asked_ = false;
    uint64_t restart_by_ = 0;  // a restart waiting for the game's save, until these SDL ticks at the latest (0: none)
    int page_ = 0;             // the page shown, for LB and RB
    bool focus_next_ = false;  // focus the settings window at the next draw (each visit's first)
    bool sdl_backend_ = false, vulkan_backend_ = false;
    unsigned zoom_ = 100;  // ... and the player's own size of it (Settings::menu_scale)
    float dpi_ = 1.0f;  // the display's scale the menu is drawn at
    bool overlay_due(bool hint, bool readouts);
    uint64_t active_ms_ = 0;   // the last input or window event, in SDL ticks (the open menu is built anew after one)
    uint64_t built_ms_ = 0;    // when the drawing was last built,
    bool built_ = false;       // and whether that was in this tick
    bool built_hint_ = false;  // what the drawing over the game holds, and the window it is for
    bool built_readouts_ = false;
    int built_w_ = 0, built_h_ = 0;
    bool drawn_ = false, peek_ = false, controls_changed_ = false, reload_textures_ = false;
    std::vector<std::string> frame_details_;
    TouchLayout touch_;
    bool touch_shown_ = false, touch_changed_ = false, arranging_ = false, scrolling_ = false;
    unsigned moving_ = TouchLayout::kControls;  // the control being moved
    float grab_x_ = 0, grab_y_ = 0;
    std::string touch_as_;                      // what touch_ was laid out for
    uint64_t hint_until_ = 0;    // SDL ticks (ms)
    Banner banner_;              // said in the hint's place
    // Setting a control by pressing it.
    unsigned player_ = 0;        // whose controls the page shows
    int capture_ = -1;           // the Control being set (or kCaptureReset, kCaptureMute), or -1
    static constexpr int kCaptureReset = int(kControlCount), kCaptureMute = kCaptureReset + 1,  // (any controller's, all)
                         kCaptureHotkey = kCaptureMute + 1, kCaptureEnd = kCaptureHotkey + int(kHotkeyCount);
    std::vector<Binding>& shared_controls(int which);
    static const char* shared_label(int which);
    int capture_pad_ = -1;  // a player with an explicitly assigned controller
    uint32_t capture_pad_id_ = 0, capture_pad_revision_ = 0;
    uint64_t capture_until_ = 0;
    uint32_t capture_held_ = 0;  // held inputs to ignore during capture, or wait for after it
    bool wait_release_ = false;  // after a pad button was taken: gamepad navigation back once it's let go
    bool restore_pending_ = false;
    std::string restore_note_;   // why a save couldn't be restored (the Game page's own)
    std::string lan_note_;       // why the LAN peers typed in were not kept
    bool history_loaded_ = false;
    std::optional<laps::Book> book_;  // (read at the first lap)
    std::vector<laps::Book::Row> times_;
    bool times_loaded_ = false;
    std::string own_addresses_;  // this computer's, looked up now and then while the page is open
    uint64_t own_addresses_at_ = 0;
    std::vector<SaveBackup> save_history_;
    std::filesystem::path restore_file_;  // the one asked about (restore_question); empty: none
    std::string restore_label_;
    bool show_cards_ = false;             // the Game page comes up at its memory cards (drop_save)
    // The memory cards (cards_section).
    bool cards_loaded_ = false;
    std::vector<CardSave> card_saves_[2];
    std::vector<std::string> card_problems_[2];
    std::string card_note_;          // what the last export, import or delete did, or why it couldn't
    Settings started_;                   // as the running game took them (waits_for_start)
    std::string start_note_;
    bool card_restart_offered_ = false;  // this game's save changed: Restart is offered, as the game reads it at its start
    char export_folder_[1024] = {};
    char import_path_[1024] = {};
    bool import_replace_ = false;
    std::vector<std::string> sound_devices_;
    std::vector<std::string> refused_pads_;                 // the controllers page: host::refused_pads(), and when read
    std::vector<std::string> unknown_pads_;                 // ... and those whose layout isn't known
    std::chrono::steady_clock::time_point refused_read_{};
    SoundFrom sound_from_ = SoundFrom::unknown;
    unsigned running_scale_ = 1;
    bool between_off_ = false, columns_off_ = false, scale_down_ = false, low_end_ = false, low_end_auto_ = false;
    // F9: the frames still to take, and those taken (raw, made into PNGs on the file thread).
    unsigned frames_wanted_ = 0;
    qilin::host::CaptureFrames frames_;
    // When F9 was pressed or the most recent frame arrived.
    uint64_t capture_last_frame_ms_ = 0, capture_last_picture_ms_ = 0;
    unsigned capture_read_failures_ = 0;
    std::string capture_name_;
};

}  // namespace mkdd
