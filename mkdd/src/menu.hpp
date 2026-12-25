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
#include <string>
#include <vector>

#include "qilin/host/capture.hpp"
#include "qilin/host/display.hpp"
#include "settings.hpp"
#include "card.hpp"
#include "save_history.hpp"

namespace mkdd {

class Menu {
public:
    // Without a window there is no menu (ok() is false); the game runs as before.
    Menu(qilin::host::Display& display, Settings& settings, std::filesystem::path folder);
    ~Menu();
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    bool ok() const { return ok_; }
    // Open and showing: the main loop shows the paused picture under it
    // (present_again) and gives the game no input.
    bool is_open() const { return open_; }
    bool is_active() const { return open_ || opening_; }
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
    // Whether the controls changed since the last call (the main loop's
    // table of them is rebuilt).
    bool take_controls_changed();
    // Whether Reload was pressed under texture packs since the last call (the load folder read again).
    bool take_reload_textures();
    // The render resolution the game is drawn at now (the main loop changes it to follow the settings).
    void set_running_scale(unsigned scale) { running_scale_ = scale; }
    // Lines under the frame-time graph (where the time goes), from the main loop.
    void set_frame_details(std::vector<std::string> lines) { frame_details_ = std::move(lines); }
    // What the GPU's load has given up for now (gpu_load.hpp), said beside the settings concerned.
    // `low_end`: from the start, for a low-end GPU (low_end_gpu), rather than for a GPU seen not keeping up.
    void set_given_up(bool between, bool columns, bool low_end) { between_off_ = between, columns_off_ = columns, low_end_ = low_end; }
    // What low_end_gpu = auto makes of this device (main.cpp, phone.hpp).
    void set_low_end_auto(bool low_end) { low_end_auto_ = low_end; }
    bool frame_times_shown() const;

    // What the game may see of a controller's buttons (host's PadButton bits; `controller` is SDL's id): Back
    // and Start held back while they may be the menu's shortcut (menu_shortcut.hpp).
    uint32_t game_pad_buttons(uint32_t controller, uint32_t buttons);

    void finish_pending_capture();

private:
    qilin::MenuShortcut menu_shortcut_;
    qilin::MenuPreviewInput preview_input_;
    bool handle(const void* sdl_event);
    void toggle();
    void close();
    void save();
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
    void draw_hint();
    void draw_frame_times();
    void begin_capture(int control);
    void end_capture(uint32_t release_buttons);
    bool capture_ready();
    uint32_t capture_buttons() const;
    void bind(const Binding& b);
    bool take_capture_frame();
    void finish_capture(bool exiting = false);
    void take_screenshot();
    std::string report_details() const;

    qilin::host::Display& display_;
    Settings& s_;
    std::filesystem::path folder_;
    bool ok_ = false, opening_ = false, open_ = false, quit_ = false, close_asked_ = false;
    uint64_t restart_by_ = 0;  // a restart waiting for the game's save, until these SDL ticks at the latest (0: none)
    bool focus_next_ = false;  // focus the settings window at the next draw (each visit's first)
    bool sdl_backend_ = false, vulkan_backend_ = false;
    unsigned zoom_ = 100;  // ... and the player's own size of it (Settings::menu_scale)
    float dpi_ = 1.0f;  // the display's scale the menu is drawn at
    bool drawn_ = false, peek_ = false, controls_changed_ = false, reload_textures_ = false;
    std::vector<std::string> frame_details_;
    uint64_t hint_until_ = 0;    // SDL ticks (ms)
    std::string banner_;         // said in the hint's place for a while (a capture's file)
    uint64_t banner_until_ = 0;
    // Setting a control by pressing it.
    unsigned player_ = 0;        // whose controls the page shows
    int capture_ = -1;           // the Control being set (kCaptureReset: the reset button), or -1
    static constexpr int kCaptureReset = int(kControlCount);
    int capture_pad_ = -1;  // a player with an explicitly assigned controller
    uint64_t capture_until_ = 0;
    uint32_t capture_held_ = 0;  // held inputs to ignore during capture, or wait for after it
    bool wait_release_ = false;  // after a pad button was taken: gamepad navigation back once it's let go
    std::string note_;           // said under the table (what moved where)
    bool restore_pending_ = false;
    std::string restore_note_;   // why a save couldn't be restored (the Game page's own)
    std::string lan_note_;       // why the LAN peers typed in were not kept
    bool history_loaded_ = false;
    std::vector<SaveBackup> save_history_;
    // The memory cards (cards_section).
    bool cards_loaded_ = false;
    std::vector<CardSave> card_saves_[2];
    std::vector<std::string> card_problems_[2];
    std::string card_note_;          // what the last export, import or delete did, or why it couldn't
    bool card_restart_offered_ = false;  // this game's save changed: Restart is offered, as the game reads it at its start
    char export_folder_[1024] = {};
    char import_path_[1024] = {};
    bool import_replace_ = false;
    std::vector<std::string> sound_devices_;
    std::vector<std::string> refused_pads_;                 // the controllers page: host::refused_pads(), and when read
    std::chrono::steady_clock::time_point refused_read_{};
    bool sound_devices_loaded_ = false;
    unsigned running_scale_ = 1;
    bool between_off_ = false, columns_off_ = false, low_end_ = false, low_end_auto_ = false;
    // F9: the frames still to take, and those taken (raw, made into PNGs on the file thread).
    unsigned frames_wanted_ = 0;
    qilin::host::CaptureFrames frames_;
    // When F9 was pressed or the most recent frame arrived.
    uint64_t capture_last_frame_ms_ = 0, capture_last_picture_ms_ = 0;
    bool capture_stuck_ = false;
};

}  // namespace mkdd
