// The settings menu (menu.hpp). Runtime code: no std::format.
#include "menu.hpp"

#include <utility>
#include <cmath>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

#include "builds.hpp"
#include "card.hpp"
#include "enhance.hpp"
#include "eth.hpp"
#include "lan.hpp"
#include "os.hpp"
#include "save_history.hpp"
#include "video.hpp"
#include "qilin/host/capture.hpp"
#include "qilin/host/file_worker.hpp"
#include "qilin/host/image.hpp"
#include "qilin/host/pacing.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"

#ifndef MKDD_VERSION
#define MKDD_VERSION "?"
#endif

namespace mkdd {
namespace host = qilin::host;

namespace {

constexpr uint64_t kHintMs = 10000;    // how long the hint shows at the start
constexpr uint64_t kBannerMs = 6000;   // and a capture's file name
constexpr uint64_t kCaptureMs = 6000;  // how long a control waits to be pressed
constexpr unsigned kCaptureFrames = 4; // F9: this many pictures in a row
#if defined(QILIN_ANDROID)  // (a phone has no F1 or Esc: the game's screen has a Settings button, GameActivity.java)
constexpr const char* kHint = "The Settings button, top right (controller: Back + Start; keyboard: F1 or Esc): settings";
#else
constexpr const char* kHint = "F1 or Esc (controller: Back + Start): settings";
#endif
// What an option that needs the game patched says beside it (enhance.hpp).
constexpr const char* kNeedsAspect = "(not yet: needs the game's cameras, culling and HUD patched; the picture is 4:3)";
constexpr const char* kNeedsFrameRate = "(not in this build: the game's two matrix loaders aren't replaced, so no pictures can be drawn between its frames)";

// ImGui's Vulkan backend loads its functions through volk's loader.
VkInstance g_instance = VK_NULL_HANDLE;
PFN_vkVoidFunction load(const char* name, void*) { return vkGetInstanceProcAddr(g_instance, name); }
void check(VkResult r) {
    if (r < 0) qilin::rt::log("settings menu: Vulkan error %d", int(r));
}

uint32_t lowest_bit(uint32_t v) { return v & (~v + 1); }

// Where the menu draws: the window less what the system covers (an iPad's
// rounded corners, the home indicator's strip: SDL's safe area; the whole
// window on a desktop), in ImGui's coordinates (the window's).
void usable_area(SDL_Window* window, ImVec2& pos, ImVec2& size) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    pos = vp->WorkPos, size = vp->WorkSize;
    SDL_Rect safe{};
    if (!window || !SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) return;
    const float x0 = std::max(pos.x, vp->Pos.x + float(safe.x)), y0 = std::max(pos.y, vp->Pos.y + float(safe.y));
    const float x1 = std::min(pos.x + size.x, vp->Pos.x + float(safe.x + safe.w));
    const float y1 = std::min(pos.y + size.y, vp->Pos.y + float(safe.y + safe.h));
    if (x1 > x0 && y1 > y0) pos = ImVec2(x0, y0), size = ImVec2(x1 - x0, y1 - y0);
}

// The menu's scale: 1.25x, as the other recomps have it, times the display's own.
float menu_scale(SDL_Window* window) {
    float dpi = SDL_GetWindowDisplayScale(window);
    // ImGui's framebuffer scale already accounts for physical pixels per window coordinate.
    const float density = SDL_GetWindowPixelDensity(window);
    if (std::isfinite(density) && density > 0.0f) dpi /= density;
    if (!std::isfinite(dpi) || dpi <= 0.0f) return 1.0f;
#if defined(QILIN_IOS)
    dpi = std::max(1.0f, dpi);
#endif
    return dpi;
}// The style at that scale, made again from the start (ScaleAllSizes multiplies what is there).
void scale_style(float dpi, unsigned zoom) {
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    const float size = 1.25f * float(std::clamp(zoom, kMenuScaleLeast, kMenuScaleMost)) / 100.0f;
    style.ScaleAllSizes(size * dpi);
    style.FontScaleMain = size;
    style.FontScaleDpi = dpi;
    ImGui::GetStyle() = style;
}
// Again when the window has moved to a display with another scale (the menu's own Display
// choice, a drag), its display's scale was changed (the menu was left at the first one's), or the player's size was.
void follow_scale(SDL_Window* window, float& dpi, unsigned& zoom, unsigned asked) {
    if (const float now = menu_scale(window); now != dpi || zoom != asked) dpi = now, zoom = asked, scale_style(now, asked);
}

// A binding as the menu shows it, a key as the keyboard's layout labels it: the settings keep SDL's
// name for the key's place, a US keyboard's label for it (the same place on any layout), so the
// key labelled A on a French keyboard is "Q" and Z on a German one "Y". The layout's label is
// shown where the menu's font has it (Latin-1), else SDL's name.
std::string input_label(const Binding& b) {
    if (b.kind != Binding::kKey) return binding_label(b);
    const SDL_Scancode place = SDL_GetScancodeFromName(b.key.c_str());
    const char* label = place == SDL_SCANCODE_UNKNOWN ? nullptr : SDL_GetKeyName(SDL_GetKeyFromScancode(place, SDL_KMOD_NONE, false));
    if (!label || !*label) return binding_label(b);
    for (const char* at = label; *at;)
        if (SDL_StepUTF8(&at, nullptr) > 0xFF) return binding_label(b);
    return label;
}

// A button that asks first, as one press put back what may have taken a while to set: true once it's confirmed.
bool ask_defaults(const char* button, const char* title, const char* question) {
    if (ImGui::Button(button)) ImGui::OpenPopup(title);
    bool yes = false;
    if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        ImGui::TextUnformatted(question);
        if (ImGui::Button("Keep mine")) ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Back to the defaults##yes")) yes = true, ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    return yes;
}

}  // namespace

Menu::Menu(host::Display& display, Settings& settings, std::filesystem::path folder)
    : display_(display), s_(settings), folder_(std::move(folder)) {
    restore_pending_ = save_restore_pending(folder_);
    auto* window = static_cast<SDL_Window*>(display.sdl_window());
    if (!window) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // the settings file is the only file
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    dpi_ = menu_scale(window);
    zoom_ = s_.menu_scale;
    scale_style(dpi_, zoom_);

    sdl_backend_ = ImGui_ImplSDL3_InitForVulkan(window);
    // Every controller works the menu, not only the first one SDL lists
    // (which can be a virtual pad, or a wheel's base).
    if (sdl_backend_) ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    host::Gpu& gpu = display.gpu();
    g_instance = gpu.instance;
    if (!sdl_backend_ || !ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, load)) {
        qilin::rt::log("the settings menu can't start (its SDL or Vulkan side)");
        return;
    }
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = gpu.instance;
    ii.PhysicalDevice = gpu.physical;
    ii.Device = gpu.device;
    ii.QueueFamily = gpu.family;
    ii.Queue = gpu.queue;
    ii.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    ii.MinImageCount = std::max(2u, display.swap_image_count());
    ii.ImageCount = ii.MinImageCount;
    ii.UseDynamicRendering = true;
    VkFormat format = display.swap_format();
    if (format != VK_FORMAT_UNDEFINED) {
        auto& rendering = ii.PipelineInfoMain.PipelineRenderingCreateInfo;
        rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &format;
    }
    ii.CheckVkResultFn = check;
    vulkan_backend_ = ImGui_ImplVulkan_Init(&ii);
    if (!vulkan_backend_) {
        qilin::rt::log("the settings menu can't start (its Vulkan side)");
        return;
    }
    display.set_overlay([this, format](VkCommandBuffer cb) mutable {
        if (!drawn_) return;
        const VkFormat current = display_.swap_format();
        if (current == VK_FORMAT_UNDEFINED) return;
        if (current != format) {
            // The old swapchain's draws have finished. Match the new attachment before recording.
            ImGui_ImplVulkan_PipelineInfo pipeline{};
            auto& rendering = pipeline.PipelineRenderingCreateInfo;
            rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachmentFormats = &current;
            ImGui_ImplVulkan_CreateMainPipeline(&pipeline);
            format = current;
        }
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cb);
    });
    display.set_event_hook([this](const void* e) { return handle(e); });
    ok_ = true;
    // (At the first start only, when there is no settings file yet: later ones know, and it lay over the
    // picture at each. The log has it every time.)
    if (s_.first_start) hint_until_ = SDL_GetTicks() + kHintMs;
    qilin::rt::log("%s", kHint);
}

Menu::~Menu() {
    display_.set_overlay(nullptr);
    display_.set_event_hook(nullptr);
    if (vulkan_backend_) {
        vkDeviceWaitIdle(display_.gpu().device);
        ImGui_ImplVulkan_Shutdown();
    }
    if (sdl_backend_) ImGui_ImplSDL3_Shutdown();
    if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
}

void Menu::notify(const std::string& text, uint64_t ms) {
    banner_ = text;
    banner_until_ = SDL_GetTicks() + ms;
}

bool Menu::take_controls_changed() {
    const bool was = controls_changed_;
    controls_changed_ = false;
    return was;
}

bool Menu::take_reload_textures() {
    const bool was = reload_textures_;
    reload_textures_ = false;
    return was;
}

// Written on the file thread: this one reads input and presents the picture, and the write's sync
// (10-150 ms on a hard disk) stopped the game each time F3 or closing the menu saved.
void Menu::save() {
    s_.fullscreen = display_.fullscreen();
    save_settings_later(folder_, s_);
}

bool Menu::handle(const void* event) {
    const SDL_Event& e = *static_cast<const SDL_Event*>(event);
    if (!ok_) return false;
    const bool lost_focus = e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                            e.type == SDL_EVENT_DID_ENTER_BACKGROUND;
    if (lost_focus) {
        menu_shortcut_.clear();
        preview_input_.clear();
    }
    const bool sync_backend = e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
                              e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
                              e.type == SDL_EVENT_WINDOW_FOCUS_LOST;
    if (sync_backend) ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND)
        ImGui::GetIO().AddFocusEvent(false);
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED || e.type == SDL_EVENT_GAMEPAD_REMAPPED)
        menu_shortcut_.remove(e.gdevice.which);

    bool pad_shortcut = false;
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START)) {
        pad_shortcut = menu_shortcut_.button(e.gbutton.which, e.gbutton.button == SDL_GAMEPAD_BUTTON_START,
                                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, open_,
                                             display_.focused() && !peek_ && !preview_input_.waiting() && capture_ < 0 && !wait_release_,
                                             SDL_GetTicks());
    }
    if (capture_ >= 0 && lost_focus) {
        end_capture(0);
        note_ = "Binding cancelled: the window lost focus.";
    }
    if (!display_.focused() && (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP ||
        e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP ||
        e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_WHEEL ||
        e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
        e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION || e.type == SDL_EVENT_TEXT_INPUT)) return false;
    const auto preview_event = preview_input_.update(e, peek_);
    if (preview_event.reveal) {
        peek_ = false;
        auto& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
    }
    if (preview_event.consume) return true;
    // Setting a control: the key pressed (pad inputs and clicks are read in tick).
    if (capture_ >= 0 && e.type == SDL_EVENT_KEY_DOWN) {
        if (!capture_ready()) return true;
        if (!e.key.repeat) {
            const char* name = SDL_GetScancodeName(e.key.scancode);
            if (e.key.scancode == SDL_SCANCODE_ESCAPE) {
                end_capture(0);
                note_.clear();
            } else if (name && *name && !key_reserved(name)) {
                bind({Binding::kKey, 0, name});
            }
        }
        return true;
    }
    const bool shown = open_ || opening_;
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            // Give an active editor or popup the first chance to handle Escape.
            if (e.key.key == SDLK_ESCAPE && open_ &&
                (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))) break;
            if (!e.key.repeat && (e.key.key == SDLK_F1 || e.key.key == SDLK_ESCAPE)) {
                toggle();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F3) {  // the frame-time readout, kept in the settings
                s_.performance_overlay = !s_.performance_overlay;
                save();  // (with the window's full screen as it is now, not as last saved)
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F9) {  // a capture of the next frames, for a report
                if (!frames_wanted_) {
                    frames_wanted_ = kCaptureFrames, frames_.clear();
                    capture_last_frame_ms_ = capture_last_picture_ms_ = SDL_GetTicks();
                }
                return true;
            }
            // F12: a screenshot, unless the player has made it a control (it isn't kept for the program).
            if (!e.key.repeat && e.key.scancode == SDL_SCANCODE_F12) {
                const auto f12 = [](const Binding& b) { return b.kind == Binding::kKey && SDL_GetScancodeFromName(b.key.c_str()) == SDL_SCANCODE_F12; };
                bool bound = std::any_of(s_.reset.begin(), s_.reset.end(), f12);
                for (const Player& pl : s_.players)
                    for (const auto& list : pl.controls) bound = bound || std::any_of(list.begin(), list.end(), f12);
                if (!bound) {
                    take_screenshot();
                    return true;
                }
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            if (capture_ >= 0 || wait_release_) break;
            // Back and Start together (alone, Start is the game's); with the
            // menu open, Start alone closes it too.
            if (pad_shortcut) {
                toggle();
                return true;
            }
            break;
        }
        default: break;
    }
    // ImGui's SDL side opens the controllers it reads at a controller's coming or going only: one
    // plugged in (or in again) while the menu was closed couldn't work it.
    if (!sync_backend && (open_ || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED))
        ImGui_ImplSDL3_ProcessEvent(&e);
    if (!shown) return false;
    switch (e.type) {  // the game doesn't see input while the menu is up
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: return true;
        default: return false;
    }
}

uint32_t Menu::game_pad_buttons(uint32_t controller, uint32_t buttons) {
    using qilin::MenuShortcut;
    constexpr uint32_t back = qilin::host::kPadBack, start = qilin::host::kPadStart;
    const unsigned physical = ((buttons & back) ? MenuShortcut::kBack : 0u) | ((buttons & start) ? MenuShortcut::kStart : 0u);
    const unsigned shown = menu_shortcut_.game_buttons(controller, physical, SDL_GetTicks());
    return (buttons & ~(back | start)) | ((shown & MenuShortcut::kBack) ? back : 0u) | ((shown & MenuShortcut::kStart) ? start : 0u);
}

void Menu::toggle() {
    if (open_ || opening_) {
        close();
        return;
    }
    history_loaded_ = false, cards_loaded_ = false;
    opening_ = true;
    request_pause(true);  // the game parks at its next retrace; tick() opens then
}

void Menu::close() {
    if (open_) save();
    if (open_) ImGui::SetWindowFocus(nullptr);
    open_ = opening_ = peek_ = false;
    preview_input_.clear();
    capture_ = -1;
    drawn_ = false;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
    wait_release_ = false;
    request_pause(false);
}

// An input presses one control: a key or the mouse one in all (the keyboard
// is everybody's), a pad's input one of its player's. The reset button's pad
// inputs are any controller's, so they leave every player's controls.
void Menu::begin_capture(int control) {
    capture_ = control;
    capture_until_ = SDL_GetTicks() + kCaptureMs;
    capture_pad_ = -1;
    if (control != kCaptureReset) {
        const auto& controller = s_.players[player_].controller;
        if (!controller.empty() && controller != "none") capture_pad_ = static_cast<int>(player_);
    }
    capture_held_ = capture_buttons();
    wait_release_ = false;
    note_.clear();
    auto& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags & ~ImGuiConfigFlags_NavEnableGamepad) | ImGuiConfigFlags_NoMouse;
}

void Menu::end_capture(uint32_t release_buttons) {
    capture_ = -1;
    capture_held_ = release_buttons;
    wait_release_ = true;
}

bool Menu::capture_ready() {
    if (!display_.focused()) {
        end_capture(0);
        note_ = "Binding cancelled: the window lost focus.";
        return false;
    }
    if (SDL_GetTicks() >= capture_until_) {
        end_capture(0);
        note_ = "Nothing was pressed: unchanged.";
        return false;
    }
    return true;
}

uint32_t Menu::capture_buttons() const {
    const uint32_t all = display_.buttons_for_menu();
    if (capture_pad_ < 0) return all;
    // The mouse is shared. A pad explicitly assigned to this player supplies the rest, with the
    // presses the open menu took from the game (pad_state alone leaves its buttons out).
    return (all & host::kPadClick) | display_.pad_buttons_for_menu(capture_pad_);
}

void Menu::bind(const Binding& b) {
    note_.clear();
    const bool reset = capture_ == kCaptureReset;
    for (unsigned p = 0; p < kPlayers; ++p) {
        if (b.kind == Binding::kPad && p != player_ && !reset) continue;
        for (unsigned c = 0; c < kControlCount; ++c) {
            auto& list = s_.players[p].controls[c];
            if (!std::erase(list, b)) continue;
            if (p != player_ || int(c) != capture_) {
                note_ = input_label(b) + " moved here from " + control_label(Control(c));
                if (p != player_) note_ += " (player " + std::to_string(p + 1) + ")";
                note_ += ".";
            }
        }
    }
    if (std::erase(s_.reset, b)) {
        if (!reset) note_ = input_label(b) + " moved here from Reset (console button).";
    }
    (reset ? s_.reset : s_.players[player_].controls[capture_]).push_back(b);
    controls_changed_ = true;
    uint32_t release_buttons = 0;
    if (b.kind == Binding::kPad) release_buttons = b.pad;
    if (b.kind == Binding::kMouse) release_buttons = b.pad ? b.pad : host::kPadClick;
    end_capture(release_buttons);
}

void Menu::tick() {
    if (!ok_) return;
    // SDL's ImGui backend shows the cursor again at every NewFrame: not while it is hidden for resting.
    if (display_.cursor_hidden()) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    else ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    for (const std::string& note : qilin::host::file_writes().take_notes()) notify(note, kBannerMs);  // (a write that failed, a capture made)
    restart_when_saved();
    if (opening_ && game_parked()) {
        opening_ = false, open_ = true, hint_until_ = 0;
        focus_next_ = true;  // (see draw: the window is focused at each visit's first frame)
        ImGui::GetIO().ClearEventsQueue();
        ImGui::GetIO().ClearInputKeys();
        ImGui::GetIO().ClearInputMouse();
    }
    ImGuiIO& io = ImGui::GetIO();
    if (open_ && capture_ >= 0 && capture_ready()) {
        // A pad's button, stick or trigger, or a click, pressed since it began sets the control.
        const uint32_t held = capture_buttons();
        const uint32_t fresh = held & ~capture_held_;
        capture_held_ &= held;  // let go, a button counts again
        if (fresh) {
            const uint32_t bit = lowest_bit(fresh);
            bind(bit == host::kPadClick ? Binding{Binding::kMouse, 0, {}} : Binding{Binding::kPad, bit, {}});
        }
    }
    // The mouse and the pad's navigation come back once the press that set a control is let go.
    if (wait_release_ && (capture_buttons() & capture_held_) == 0) {
        io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
        wait_release_ = false;
    }
    // Finish partial reports if the game pauses or no readable frame arrives for a second.
    if (frames_wanted_) {
        const auto now = SDL_GetTicks();
        if (open_ || now - capture_last_picture_ms_ >= 1000) {
            capture_stuck_ = !open_ && now - capture_last_frame_ms_ >= 1000;
            if (!open_) {
                if (capture_stuck_) qilin::rt::log("F9: no new frame for a second: finishing the capture");
                else qilin::rt::log("F9: no readable frame for a second: finishing the capture");
            }
            if (frames_.empty()) take_capture_frame();
            finish_capture();
            capture_stuck_ = false;
        }
    }
    if (open_) {
        follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, zoom_, s_.menu_scale);
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        if (!display_.focused() || peek_ || preview_input_.waiting())
            ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ImGui::NewFrame();
        if (!peek_) draw_menu();
        ImGui::Render();
        drawn_ = true;
        display_.set_picture(picture_of(s_));  // shown at once, under the menu
        if (close_asked_ || quit_) {
            close_asked_ = false;
            if (quit_) save();
            else close();
        }
        return;
    }
    const bool hint = SDL_GetTicks() < hint_until_ || SDL_GetTicks() < banner_until_;
    if (hint || s_.performance_overlay) {
        follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, zoom_, s_.menu_scale);
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        if (!display_.focused() || peek_ || preview_input_.waiting())
            ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ImGui::NewFrame();
        if (hint) draw_hint();
        if (s_.performance_overlay) draw_frame_times();
        ImGui::Render();
        drawn_ = true;
        return;
    }
    drawn_ = false;
}

bool Menu::frame_times_shown() const { return s_.performance_overlay; }

void Menu::frame_shown() {
    if (!ok_ || !frames_wanted_) return;
    capture_last_frame_ms_ = SDL_GetTicks();
    if (!take_capture_frame()) return;
    capture_last_picture_ms_ = SDL_GetTicks();
    if (--frames_wanted_ == 0) finish_capture();
}

bool Menu::take_capture_frame() {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba = display_.capture(w, h);
    // Kept as read back: the PNG is made on the file thread with the archive (capture.hpp's CaptureFrames).
    const host::CaptureFrames::Kept kept = frames_.add(std::move(rgba), w, h);
    if (kept == host::CaptureFrames::Kept::first_encoded)
        qilin::rt::log("capture: the pictures are large: the rest are made into PNGs as they are taken (%zu MB kept raw)",
                       frames_.raw_bytes() >> 20);
    return kept != host::CaptureFrames::Kept::none;
}

// captures/capture-<date>-<time>.tar in the data folder: the pictures, the
// log so far, the settings, and what the program knows of the machine.
void Menu::finish_pending_capture() {
    if (!frames_wanted_) return;
    finish_capture(true);
}

// The version, the system, the graphics and what the player has changed: nothing that names anyone.
std::string Menu::report_details() const {
    const host::Gpu& gpu = display_.gpu();
    int w = 0, h = 0;
    if (auto* window = static_cast<SDL_Window*>(display_.sdl_window())) SDL_GetWindowSizeInPixels(window, &w, &h);
    char line[200];
    std::string text = std::string("Mario Kart: Double Dash!! QilinRecomp ") + MKDD_VERSION + " (" + qilin::rt::platform() + ")\n";
    std::snprintf(line, sizeof line, "System: %s, %d threads, %d MB of memory\n", SDL_GetPlatform(), SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM());
    text += line;
    text += "Graphics: " + gpu.name + ", " + gpu.driver + "\n";
    std::snprintf(line, sizeof line, "Window: %dx%d%s, %.2f Hz, render resolution %ux\n", w, h, display_.fullscreen() ? ", full screen" : "",
                  g_display_hz.load(std::memory_order_relaxed), running_scale_);
    text += line;
    return text + "Settings not at their defaults: " + changed_settings(s_) + "\n";
}

void Menu::finish_capture(bool exiting) {
    frames_wanted_ = 0;
    qilin::rt::flush_log();
    std::fflush(nullptr);  // the log, as far as it has got
    // What only this thread knows is gathered here; the archive (megabytes, synced) is written on the
    // file thread, as the game goes on: it stopped the picture for the write. Its banner comes back
    // through the worker's notes (tick).
    std::string info = std::string("Mario Kart: Double Dash!! QilinRecomp ") + MKDD_VERSION + " (" + qilin::rt::platform() + ")\n";
    info += "graphics device: " + display_.device_name() + ", " + display_.gpu().driver + "\n";
    info += "settings changed from the defaults: " + changed_settings(s_) + "\n";
    info += "render resolution: " + std::to_string(running_scale_) + "x\n";
    char line[160];
    std::snprintf(line, sizeof line, "display refresh: %.3f Hz\n", g_display_hz.load(std::memory_order_relaxed));
    info += line;
    const host::FrameTimes::Summary ft = display_.frame_times().summary();
    std::snprintf(line, sizeof line, "frame times: %.1f fps (%.2f ms), 1%% low %.1f, 0.1%% low %.1f, worst %.1f ms over %u frames\n", ft.fps,
                  ft.average_ms, ft.low1_fps, ft.low01_fps, ft.worst_ms, unsigned(ft.frames));
    info += line;
    for (const std::string& detail : frame_details_) info += detail + "\n";
    info += "frames captured: " + std::to_string(frames_.size()) +
            (exiting ? " (capture ended when the game closed)\n"
             : open_ ?  " (capture ended while settings paused the game)\n"
             : capture_stuck_ ? " (the game stopped drawing before capture completed)\n"
                              : "\n");
    info += "game frames so far: " + std::to_string(frame_count()) + "\n";
    qilin::host::file_writes().post([folder = folder_, frames = std::exchange(frames_, {}), ini = settings_text(s_), text = std::move(info)]() mutable -> std::string {
        const std::filesystem::path dir = folder / "captures";
        std::error_code ec;
        std::filesystem::create_directories(qilin::rt::storage_path(dir), ec);  // (a long path on Windows, as the archive is opened)
        if (ec) qilin::rt::log("capture: the folder %s can't be made: %s", qilin::utf8_path(dir).c_str(), ec.message().c_str());
        const std::string name = qilin::host::capture_archive_name();
        const std::filesystem::path file = dir / (name + ".tar");
        const std::vector<std::vector<uint8_t>> pngs = frames.take_pngs();
        host::TarWriter tar(file);
        for (size_t i = 0; i < pngs.size(); ++i)
            tar.add(name + "/frame_" + std::to_string(i + 1) + ".png", pngs[i].data(), pngs[i].size());
        tar.add_text(name + "/mkdd.ini", ini);
        tar.add_text_file(name + "/mkdd.log", folder / "mkdd.log");  // (a run with MKDD_SAVE_DIR elsewhere has none here: left out)
        tar.add_text(name + "/info.txt", text);
        const bool ok = tar.close();
        std::string banner = ok ? "Captured for a report: " + qilin::utf8_path(file) : "The capture couldn't be written to " + qilin::utf8_path(file);
        qilin::rt::log("%s", banner.c_str());
        return banner;
    });
}

// F12: the last picture as it is shown (the settings' passes and look; not the menu over it), as a PNG in
// screenshots/ in the data folder, named by the time. Taken here; encoded and written (synced) on the
// file thread, as the game goes on.
void Menu::take_screenshot() {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
    try {
        rgba = display_.capture(w, h);
    } catch (const std::bad_alloc&) {
        rgba.clear();
    }
    if (rgba.empty() || size_t{w} * h * 4 != rgba.size()) {
        notify("No picture to save yet.", kBannerMs);
        return;
    }
    char stamp[32] = "unknown";
    const std::time_t now = std::time(nullptr);
    if (const std::tm* local = std::localtime(&now)) std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", local);
    qilin::host::file_writes().post([folder = folder_, base = std::string("mkdd-") + stamp, w, h, picture = std::move(rgba)]() mutable -> std::string {
        // Opaque whatever the window's format kept in its alpha: a viewer showed a picture with a
        // transparent alpha as a checkerboard.
        for (size_t i = 3; i < picture.size(); i += 4) picture[i] = 255;
        const std::filesystem::path dir = folder / "screenshots";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::string error;
        for (int n = 1; n < 100; ++n) {
            const std::filesystem::path file = dir / ((n == 1 ? base : base + "-" + std::to_string(n)) + ".png");
            const host::NewPng made = host::save_new_png(file, w, h, picture.data(), error);
            if (made == host::NewPng::kept) continue;  // (one this second already: the next name)
            std::string banner = made == host::NewPng::written ? "Screenshot: " + qilin::utf8_path(file)
                                                               : "The screenshot couldn't be saved to " + qilin::utf8_path(file) + ": " + error;
            qilin::rt::log("%s", banner.c_str());
            return banner;
        }
        return "The screenshot couldn't be saved: too many in this second.";
    });
}

// F3: how evenly frames reach the screen, top left. The lows are the frame
// rates of the slowest 1% and 0.1% of frames over the last 20 s.
void Menu::draw_frame_times() {
    const host::FrameTimes& t = display_.frame_times();
    const host::FrameTimes::Summary s = t.summary();
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(ImVec2(at.x + 8.0f, at.y + 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##frame times", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    if (s.frames == 0) {
        ImGui::TextUnformatted("frame times: waiting for frames");
    } else {
        ImGui::Text("%.1f fps  %.2f ms", s.fps, s.average_ms);
        ImGui::Text("1%% low %.1f  0.1%% low %.1f", s.low1_fps, s.low01_fps);
        ImGui::Text("worst %.1f ms", s.worst_ms);
        // The game draws 59.94 frames a second, as on the console; a faster
        // display shows each one more than once, with less wait before it's seen.
        const double hz = mkdd::g_display_hz.load(std::memory_order_relaxed);
        if (hz > 0) {
            const double field_hz = vi_field_hz();
            const host::RetraceRate r = host::retrace_rate(uint32_t(std::lround(hz * 1000.0)), 1000, s_.vsync, s_.variable_refresh, field_hz);
            if (r.locked && r.every >= 2) ImGui::Text("display %.0f Hz: each frame shown %u times", hz, r.every);
            else if (!r.locked && s_.vsync && !s_.variable_refresh)
                ImGui::Text("display %.1f Hz: not a multiple of %s (uneven)", hz, field_hz < 55 ? "50" : "59.94");
            else ImGui::Text("display %.0f Hz", hz);
        }
        std::array<float, 240> samples;
        const auto recent = t.recent(samples);
        ImGui::PlotLines("##ft", recent.data(), int(recent.size()), 0, nullptr, 0.0f, 50.0f, ImVec2(240.0f, 48.0f));
    }
    for (const std::string& line : frame_details_) ImGui::TextUnformatted(line.c_str());
    ImGui::End();
}

void Menu::draw_hint() {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    const float pad = 12.0f;
    ImGui::SetNextWindowPos(ImVec2(at.x + pad, at.y + size.y - pad), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted(SDL_GetTicks() < banner_until_ ? banner_.c_str() : kHint);
    ImGui::End();
}

void Menu::draw_menu() {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowBgAlpha(0.88f);
    // close() clears ImGui's focus, and ImGui focuses a window by itself only when it is new or missed a frame:
    // with no frames between visits the window would open unfocused, and a controller or the keyboard can't move in it
    // (ToyCommander issue 11). So it is focused at the first frame of every visit.
    if (std::exchange(focus_next_, false)) ImGui::SetNextWindowFocus();
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted("Mario Kart: Double Dash!! - settings (the game is paused)");
    // Close and Quit, top right on every page, as in the other recomps.
    const ImGuiStyle& st = ImGui::GetStyle();
    const float buttons = ImGui::CalcTextSize("Close (Esc)").x + ImGui::CalcTextSize("Quit the game").x +
                          4 * st.FramePadding.x + st.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float offset = available - buttons;
    if (offset >= ImGui::GetItemRectMax().x - ImGui::GetCursorScreenPos().x + st.ItemSpacing.x)
        ImGui::SameLine(ImGui::GetCursorPosX() + offset);
    if (ImGui::Button("Close (Esc)")) close_asked_ = true;  // tick() closes it, once the frame is built
    if (available >= buttons) ImGui::SameLine();
    if (ImGui::Button("Quit the game")) ImGui::OpenPopup("Quit the game?");
    quit_popup();
    ImGui::Separator();
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
    if (ImGui::BeginTabBar("pages")) {
        if (ImGui::BeginTabItem("Controls")) {
            controls_page();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Display")) {
            display_page();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Game")) {
            game_page();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::PopItemWidth();
    if (!banner_.empty() && SDL_GetTicks() < banner_until_) ImGui::TextWrapped("%s", banner_.c_str());
    ImGui::End();
}

// Quit asks first: beside Close, one slip of a click (or a controller's press) ended the race.
void Menu::quit_popup() {
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Quit the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ImGui::TextUnformatted("Quit the game? A race or cup under way is lost; what the game has saved is kept.");
    if (ImGui::Button("Keep playing")) ImGui::CloseCurrentPopup();
    if (ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    if (ImGui::Button("Quit")) quit_ = true, ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// In the middle of a save (several calls, the game parked between or in them) the menu closes and the
// game runs on until it is done (tick), as for a quit: ended there, the save was lost, or left half made.
void Menu::restart_game() {
    if (card_saving(kCardQuietNs)) {
        restart_by_ = SDL_GetTicks() + 5000;
        close_asked_ = true;
        notify("The game finishes its save, then starts again.");
        return;
    }
    restart_now();
}

// The restart waiting for the game's save: once the card is quiet (or the time is up) the game is
// parked again, and then it goes.
void Menu::restart_when_saved() {
    if (!restart_by_ || open_) return;
    const uint64_t now = SDL_GetTicks();
    if (!opening_) {
        if (card_saving(kCardQuietNs) && now < restart_by_) return;
        opening_ = true;
        request_pause(true);
    } else if (game_parked() || now >= restart_by_ + 2000) {
        restart_now();
    }
}

void Menu::restart_now() {
    // (Only with the game parked: the cards are its thread's.)
    if (!game_parked()) qilin::rt::log("restart: the game didn't stop for it");
    else if (const unsigned made = card_finish_now())
        qilin::rt::log("restart: %u memory card change%s under way made first", made, made == 1 ? "" : "s");
    restart_program();
}

void Menu::controls_page() {
    ImGui::SeparatorText("Controllers");
    const auto devices = display_.controllers();
    if (devices.empty()) ImGui::TextDisabled("None connected: the keyboard plays the first controller port.");
    for (const auto& device : devices) ImGui::BulletText("%s", device.name.c_str());
    // (Read every two seconds: a system file on Linux, nothing elsewhere.)
    if (const auto now = std::chrono::steady_clock::now(); refused_read_ == std::chrono::steady_clock::time_point{} || now - refused_read_ > std::chrono::seconds(2))
        refused_pads_ = host::refused_pads(), refused_read_ = now;
    for (const std::string& name : refused_pads_)
        ImGui::TextWrapped("%s is connected, but this user may not read it: install your distribution's steam-devices package (its udev rules) and connect it again.",
                           name.c_str());
    // The four ports: who plays each.
    if (ImGui::BeginTable("ports", 4, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Port", ImGuiTableColumnFlags_WidthStretch, 0.12f);
        ImGui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthStretch, 0.40f);
        ImGui::TableSetupColumn("Now", ImGuiTableColumnFlags_WidthStretch, 0.33f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.15f);
        for (unsigned p = 0; p < kPlayers; ++p) {
            Player& pl = s_.players[p];
            ImGui::PushID(int(p));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Player %u", p + 1);
            ImGui::TableNextColumn();
            std::string preview = pl.controller.empty() ? "Automatic" : pl.controller == "none" ? "None" : "Saved controller (disconnected)";
            for (const auto& device : devices)
                if (device.key == pl.controller) preview = device.name;
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##controller", preview.c_str())) {
                if (ImGui::Selectable("Automatic", pl.controller.empty())) pl.controller.clear();
                if (ImGui::Selectable("None", pl.controller == "none")) pl.controller = "none";
                for (const auto& device : devices) {
                    bool taken = false;  // somebody else's by name
                    for (unsigned o = 0; o < kPlayers; ++o) taken = taken || (o != p && s_.players[o].controller == device.key);
                    ImGui::PushID(int(device.id));
                    ImGui::BeginDisabled(taken);
                    if (ImGui::Selectable(device.name.c_str(), pl.controller == device.key)) pl.controller = device.key;
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::TableNextColumn();
            bool keys = false;
            for (unsigned c = 0; c < kControlCount; ++c)
                for (const Binding& b : pl.controls[c]) keys = keys || b.kind != Binding::kPad;
            const bool pad = display_.pad_connected(int(p));
            ImGui::AlignTextToFramePadding();
            if (pad) ImGui::Text("%s%s", display_.player_controller_name(int(p)).c_str(), keys ? " + keyboard" : "");
            else ImGui::TextDisabled(keys ? "The keyboard" : "Not connected");
            ImGui::TableNextColumn();
            ImGui::Checkbox("Rumble", &pl.rumble);
            // The steering wheel: the game's own wheel support (pad.cpp), from the next time the
            // game looks at the port (a new race or menu).
            ImGui::Checkbox("Wheel", &pl.wheel);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The port holds the Logitech Speed Force wheel: the stick steers, A and B are the pedals, "
                                  "L and R the paddles; the wheel's force feedback is the rumble.");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    {
        std::array<std::string, host::kPlayerPlaces> chosen;
        for (unsigned p = 0; p < kPlayers; ++p) chosen[p] = s_.players[p].controller;
        display_.set_player_controllers(chosen);  // "Now" follows the choice at once
    }
    if (ImGui::Button("Reset automatic player order")) display_.reset_player_order();
    ImGui::TextDisabled("Automatic: controllers take the ports in the order each first has a button pressed (%d have), and keep "
                        "them while unplugged. A port with keys is always connected.", display_.joined_pads());
    const auto percent = [](const char* label, unsigned& value, int lo, int hi) {
        int v = int(value);
        if (ImGui::SliderInt(label, &v, lo, hi, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v);
    };
    percent("Stick dead zone", s_.stick_deadzone, 0, 50);
    percent("Trigger click (where L and R press)", s_.trigger_threshold, 5, 95);
    percent("Stick press threshold (a stick bound to a button)", s_.stick_threshold, 5, 95);
    percent("Rumble strength", s_.rumble_strength, 0, 100);
    ImGui::SameLine();
    if (ImGui::Button("Try it")) display_.try_rumble(s_.rumble_strength);
    display_.set_input_thresholds(s_.stick_threshold, s_.trigger_threshold);

    ImGui::SeparatorText("The GameCube controller's controls");
    for (unsigned p = 0; p < kPlayers; ++p) {
        if (p) ImGui::SameLine();
        char label[16];
        std::snprintf(label, sizeof label, "Player %u", p + 1);
        ImGui::BeginDisabled(capture_ >= 0);
        if (ImGui::RadioButton(label, player_ == p)) player_ = p, note_.clear();
        ImGui::EndDisabled();
    }
    auto& controls = s_.players[player_].controls;
    if (ImGui::BeginTable("bindings", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ImGui::TableSetupColumn("Pressed by (click one to remove it)", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.15f);
        ImGui::TableHeadersRow();
        for (unsigned c = 0; c < kControlCount; ++c) {
            ImGui::PushID(int(c));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(control_label(Control(c)));
            ImGui::TableNextColumn();
            if (capture_ == int(c)) {
                const uint64_t left = capture_until_ > SDL_GetTicks() ? (capture_until_ - SDL_GetTicks() + 999) / 1000 : 0;
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Press a key, a pad's button, stick or trigger, or click... (Esc: cancel, %u s)",
                                   unsigned(left));
            } else {
                auto& list = controls[c];
                if (list.empty()) ImGui::TextDisabled("unused");
                for (size_t i = 0; i < list.size(); ++i) {
                    ImGui::PushID(int(i));
                    if (i) ImGui::SameLine();
                    if (ImGui::SmallButton(input_label(list[i]).c_str())) {
                        list.erase(list.begin() + std::ptrdiff_t(i));
                        controls_changed_ = true;
                        note_.clear();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(capture_ >= 0);
            if (ImGui::SmallButton("Add")) {
                begin_capture(int(c));
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    // The console's reset button, everybody's.
    if (ImGui::BeginTable("console", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Console", ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ImGui::TableSetupColumn("Pressed by", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.15f);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Reset (console button)");
        ImGui::TableNextColumn();
        if (capture_ == kCaptureReset) {
            const uint64_t left = capture_until_ > SDL_GetTicks() ? (capture_until_ - SDL_GetTicks() + 999) / 1000 : 0;
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Press a key, any pad's button, or click... (Esc: cancel, %u s)", unsigned(left));
        } else {
            if (s_.reset.empty()) ImGui::TextDisabled("unused");
            for (size_t i = 0; i < s_.reset.size(); ++i) {
                ImGui::PushID(int(i) + 1000);
                if (i) ImGui::SameLine();
                if (ImGui::SmallButton(input_label(s_.reset[i]).c_str())) {
                    s_.reset.erase(s_.reset.begin() + std::ptrdiff_t(i));
                    controls_changed_ = true;
                    note_.clear();
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
        }
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(capture_ >= 0);
        if (ImGui::SmallButton("Add##reset")) {
            begin_capture(kCaptureReset);
        }
        ImGui::EndDisabled();
        ImGui::EndTable();
    }
    if (!note_.empty()) ImGui::TextUnformatted(note_.c_str());
    if (ask_defaults("Back to the defaults", "Back to the defaults?", "Put every control of this player back to its default inputs? The ones set are lost.")) {
        // (Keys the first player's defaults name leave whoever had them: a key presses one control.)
        default_controls(s_, player_);
        // The reset button too: a default (Return is Start) left on it as well would reset the game at a press.
        std::erase_if(s_.reset, [&](const Binding& b) {
            for (unsigned k = 0; k < kControlCount; ++k)
                if (std::find(controls[k].begin(), controls[k].end(), b) != controls[k].end()) return true;
            return false;
        });
        for (unsigned p = 0; p < kPlayers; ++p)
            for (unsigned c = 0; p != player_ && c < kControlCount; ++c)
                std::erase_if(s_.players[p].controls[c], [&](const Binding& b) {
                    if (b.kind == Binding::kPad) return false;
                    for (unsigned k = 0; k < kControlCount; ++k)
                        if (std::find(controls[k].begin(), controls[k].end(), b) != controls[k].end()) return true;
                    return false;
                });
        controls_changed_ = true;
        note_.clear();
    }
    ImGui::TextWrapped("Pad inputs are the player's own controller's, by an Xbox pad's names; by default its buttons are the GameCube's by "
                       "position (pad X is B, pad B is X), a shoulder button is Z and the triggers are L and R. A stick or trigger on the "
                       "sticks, L or R is analogue; a key or button there presses all the way. A key presses one control.");
    ImGui::TextWrapped("Reset is the console's button: held while pressed, and the game's own reset follows (back to its start; a race "
                       "or cup being played is lost). Unused by default for that reason.");
    ImGui::TextDisabled("F1 or Esc (controller: Back + Start): this menu. F3: frame times. F9: capture frames for a report. F12: a screenshot. F11 or Alt+Enter: full screen.");
}

void Menu::display_page() {
    bool original = bool(s_.enhanced_display);
    if (ImGui::Checkbox("Original", &original)) set_original_display(s_, original);
    if (original) {
        ImGui::TextWrapped("Resume the game to compare. Untick Original to use your display settings.");
        return;
    }
    {
        ImGui::TextUnformatted("Presets:");
        ImGui::SameLine();
        if (ImGui::Button("Low-end")) apply_preset(s_, true);
        ImGui::SameLine();
        if (ImGui::Button("Desktop")) apply_preset(s_, false);
        ImGui::SameLine();
        if (ask_defaults("Picture back to the defaults", "Picture back to the defaults?",
                         "Put every picture setting back to its default?\nThe window, the display, the graphics device and the texture packs stay."))
            picture_defaults(s_);
        ImGui::TextDisabled("Low-end: 1x, the console's shape and frame rate. Desktop: auto resolution, 16x filtering, 4x MSAA, the screen's shape,\n"
                            "the display's frame rate.");
    }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // mobile: the whole screen, always
    ImGui::SeparatorText("Window");
    bool full = display_.fullscreen();
    if (ImGui::Checkbox("Full screen (F11 or Alt+Enter)", &full)) {
        display_.set_fullscreen(full);
        s_.fullscreen = full;
    }
    {
        const std::string current = s_.monitor.empty() ? "The main display" : s_.monitor;
        if (ImGui::BeginCombo("Display", current.c_str())) {
            if (ImGui::Selectable("The main display", s_.monitor.empty())) {
                s_.monitor.clear();
                display_.move_to("");
            }
            const std::vector<std::string> names = display_.monitors();
            for (size_t i = 0; i < names.size(); ++i) {
                ImGui::PushID(int(i));
                if (ImGui::Selectable(names[i].c_str(), names[i] == s_.monitor)) {
                    s_.monitor = names[i];
                    display_.move_to(names[i]);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
#endif

    ImGui::SeparatorText("Picture");
    char label[96];
    {
        // The picture's shape: the game's cameras would widen to it (enhance.hpp).
        struct Shape {
            unsigned w, h;
            const char* name;
        };
        static constexpr Shape kShapes[] = {
            {0, 0, "Auto (the screen's shape)"}, {4, 3, "4:3 (the original)"}, {16, 10, "16:10"},
            {16, 9, "16:9"}, {64, 27, "21:9 ultrawide"}, {32, 9, "32:9 super ultrawide"},
        };
        const bool can = enhance::aspect_supported();
        std::string current = std::to_string(s_.aspect_w) + ":" + std::to_string(s_.aspect_h);
        for (const Shape& k : kShapes)
            if (k.w == s_.aspect_w && k.h == s_.aspect_h) current = k.name;
        ImGui::BeginDisabled(!can);
        if (ImGui::BeginCombo("Aspect ratio", current.c_str())) {
            for (const Shape& k : kShapes)
                if (ImGui::Selectable(k.name, k.w == s_.aspect_w && k.h == s_.aspect_h)) s_.aspect_w = k.w, s_.aspect_h = k.h;
            ImGui::EndCombo();
        }
        static constexpr const char* kHud[] = {"At the screen's edges", "In the middle 4:3 (as on a 4:3 TV)", "Stretched (as the game draws it)"};
        int hud = int(s_.hud);
        if (ImGui::Combo("HUD (wider than 4:3)", &hud, kHud, 3)) s_.hud = Hud(hud);
        ImGui::EndDisabled();
        ImGui::TextDisabled("%s", can ? "(wider: more at the sides; any width:height in mkdd.ini)" : kNeedsAspect);
        // The HUD moved in from the screen's edges (hud.hpp's insets), as in the other Qilin recomps.
        static constexpr const char* kPlacement[] = {"Original", "Custom"};
        int placement = int(s_.hud_placement);
        if (ImGui::Combo("HUD placement", &placement, kPlacement, 2)) s_.hud_placement = HudPlacement(placement);
        if (s_.hud_placement == HudPlacement::custom) {
            int x = int(s_.hud_inset_x), y = int(s_.hud_inset_y);
            if (ImGui::SliderInt("Horizontal inset", &x, 0, int(kHudInsetMost), "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_x = unsigned(x);
            if (ImGui::SliderInt("Vertical inset", &y, 0, int(kHudInsetMost), "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_y = unsigned(y);
        }
        if (ImGui::Button("Reset to original")) s_.hud_placement = HudPlacement::original, s_.hud_inset_x = s_.hud_inset_y = 0;
        ImGui::TextDisabled("Parts at the sides move in by the horizontal inset, and those also at the top or bottom by the vertical one;\n"
                            "the middle stays. In play only: menus and movies keep the game's own layout.");
    }
    {
        // The render resolution, with the size it gives.
        const auto name = [&](unsigned k) -> const char* {
            if (k == 0) {
#if defined(QILIN_ANDROID)
                return "Auto (1x)";
#else
                std::snprintf(label, sizeof label, "Auto (the window's size: %ux now)", running_scale_);
                return label;
#endif
            }
            std::snprintf(label, sizeof label, k == 1 ? "%ux, %ux%u (the original)" : "%ux, %ux%u", k, 640 * k, 480 * k);
            return label;
        };
        const std::string current = name(std::min(s_.scale, 8u));
        if (ImGui::BeginCombo("Render resolution", current.c_str())) {
            for (unsigned k = 0; k <= 8; ++k)
                if (ImGui::Selectable(name(k), s_.scale == k)) s_.scale = k;
            ImGui::EndCombo();
        }
        if (columns_off_)
            ImGui::TextDisabled(low_end_ ? "Auto has halved the picture's columns for a low-end GPU (below); they come back when it has room. 1x keeps them all."
                                         : "Auto has halved the picture's columns for now: this device's GPU couldn't keep up. 1x keeps them all.");
        // A low-end GPU (gpu_load.hpp, phone.hpp): starts with what it would likely give up.
        const char* const low_end_auto = low_end_auto_ ? "Auto (this device's: on)" : "Auto (this device's: off)";
        const char* const low_end_names[] = {low_end_auto, "On", "Off"};
        int low_end = int(s_.low_end_gpu);
        if (ImGui::Combo("Low-end GPU", &low_end, low_end_names, 3)) s_.low_end_gpu = LowEndGpu(low_end);
        ImGui::TextDisabled("On: half the columns of a wide picture (with Auto resolution) and no pictures between frames from the start,\n"
                            "each back when the GPU's times show room. Auto is on for small phone GPUs (Mali-G52 and the like) and\n"
                            "phones with 4 GB of memory or less, never on a computer.");
#if !defined(QILIN_ANDROID)
        ImGui::TextDisabled(s_.scale == 0 ? "Auto follows the window's height. The GPU's work grows with the square."
                                          : "The GPU's work grows with the square: 4x is 16 times the pixels of 1x.");
#endif
    }
    int mode = int(s_.scaling);
    ImGui::RadioButton("Whole multiples (sharpest)", &mode, int(host::Scaling::integer));
    ImGui::SameLine();
    ImGui::RadioButton("Fit (keeps its shape)", &mode, int(host::Scaling::fit));
    ImGui::SameLine();
    ImGui::RadioButton("Fill the window", &mode, int(host::Scaling::stretch));
    s_.scaling = host::Scaling(mode);
    ImGui::Checkbox("SMAA anti-aliasing", &s_.smaa);
    ImGui::SameLine();
    ImGui::TextDisabled("(smooths jagged edges; with a higher render resolution, smoother still)");
    ImGui::BeginDisabled(!display_.fsr_available());
    ImGui::Checkbox("AMD FSR 1 upscaling", &s_.fsr);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled(!display_.fsr_available()                    ? "(this graphics device has no compute shaders)"
                        : s_.scaling == host::Scaling::integer ? "(not at whole multiples)"
                                                               : "(where the picture is shown larger than it's drawn)");
    if (s_.fsr) {
        int sharp = int(s_.sharpness);
        if (ImGui::SliderInt("FSR sharpness", &sharp, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.sharpness = unsigned(sharp);
    }
    int look = int(s_.look);
    ImGui::RadioButton("Plain", &look, int(host::Look::plain));
    ImGui::SameLine();
    ImGui::RadioButton("CRT television", &look, int(host::Look::crt));
    s_.look = host::Look(look);
    if (s_.look == host::Look::crt) {
        int scan = int(s_.scanlines), mask = int(s_.mask);
        if (ImGui::SliderInt("Scanlines", &scan, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.scanlines = unsigned(scan);
        if (ImGui::SliderInt("Phosphor stripes", &mask, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.mask = unsigned(mask);
        ImGui::TextDisabled("The raster is the console's own lines: it shows best at Whole multiples, or a large window.");
    } else {
        ImGui::Checkbox("Smooth (bilinear; off: sharp pixels)", &s_.smooth);
    }
    // (Full screen's mode depends on vsync too: without it, the desktop's own.)
    [[maybe_unused]] const bool was_vsync = s_.vsync;
    ImGui::Checkbox("Vsync (off: the lowest latency, may tear)", &s_.vsync);
    {
        static constexpr const char* kRates[] = {"60 (original)", "The display's refresh rate", "Unlimited", "A number of my own"};
        const bool can = enhance::frame_rate_supported();
        int rate = int(s_.frame_rate);
        ImGui::BeginDisabled(!can);
        if (ImGui::Combo("Frame rate", &rate, kRates, 4)) s_.frame_rate = FrameRate(rate);
        if (s_.frame_rate == FrameRate::custom) {
            int hz = int(std::clamp(s_.frame_rate_hz, kFrameRateLeast, kFrameRateMost));
            if (ImGui::SliderInt("Pictures a second", &hz, int(kFrameRateLeast), int(kFrameRateMost), "%d", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic))
                s_.frame_rate_hz = unsigned(hz);
            // Left at 60, it's the file's "60" (each frame as it comes), as it would read back at the next start.
            if (ImGui::IsItemDeactivatedAfterEdit() && s_.frame_rate_hz == 60) s_.frame_rate = FrameRate::original;
        }
        ImGui::EndDisabled();
        // The game computes 59.94 frames a second whatever is chosen; more are pictures drawn between them.
        ImGui::TextDisabled("%s", !can ? kNeedsFrameRate
                                  : s_.frame_rate == FrameRate::display
                                      ? "(pictures drawn between the game's 60 frames, one for each refresh of a faster display; one frame, 17 ms, later)"
                                  : s_.frame_rate == FrameRate::unlimited
                                      ? "(pictures between the game's 60 frames as fast as they draw, without vsync; one frame, 17 ms, later)"
                                  : s_.frame_rate == FrameRate::custom
                                      ? "(Ctrl+click to type a number; with vsync, no more than the display's refresh; one frame, 17 ms, later)"
                                      : "(each of the game's frames as it comes, as on the console)");
        if (between_off_)
            ImGui::TextDisabled(low_end_ ? "Off for a low-end GPU (Display, Low-end GPU) until the GPU's times show room."
                                         : "Off for now: this device's GPU couldn't keep up with the game itself. Choose a rate again to retry.");
    }
    ImGui::BeginDisabled(!display_.gpu().present_wait);
    ImGui::Checkbox("Low latency (with vsync: at most one frame waiting)", &s_.low_latency);
    ImGui::EndDisabled();
    if (!display_.gpu().present_wait) {
        ImGui::SameLine();
        ImGui::TextDisabled("(this graphics device can't wait for a frame to reach the screen)");
    }
    ImGui::Checkbox("Frame times (F3)", &s_.performance_overlay);
    {
        // (A list, not a slider: one that grows while it's dragged runs from under the mouse.)
        char size[16];
        std::snprintf(size, sizeof size, "%u%%", s_.menu_scale);
        if (ImGui::BeginCombo("This menu's size", size)) {
            for (unsigned k = kMenuScaleLeast; k <= kMenuScaleMost; k += 25) {
                std::snprintf(size, sizeof size, "%u%%", k);
                if (ImGui::Selectable(size, s_.menu_scale == k)) s_.menu_scale = k;
            }
            ImGui::EndCombo();
        }
    }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // mobile: the display's own refresh, no modes to choose
    ImGui::SeparatorText("Refresh rate");
    const bool was_match = s_.match_refresh, was_vrr = s_.variable_refresh;
    ImGui::Checkbox("Fullscreen at a multiple of 60 Hz (120 Hz on a 144 Hz monitor)", &s_.match_refresh);
    ImGui::Checkbox("Variable refresh (G-Sync, FreeSync: on in the driver too)", &s_.variable_refresh);
    if ((was_match != s_.match_refresh || was_vrr != s_.variable_refresh || was_vsync != s_.vsync) && display_.fullscreen()) {
        display_.set_picture(picture_of(s_));
        display_.set_fullscreen(true);  // the mode for the new choice
    }
    if (!display_.mode_note().empty()) ImGui::TextWrapped("%s", display_.mode_note().c_str());
#endif
    if (ImGui::Button("Look at the picture")) peek_ = true;
    ImGui::SameLine();
    ImGui::TextDisabled("(any key or button comes back)");

    ImGui::SeparatorText("Enhancements");
    const float limit = display_.gpu().max_anisotropy;
    ImGui::BeginDisabled(limit <= 1.0f);
    static constexpr unsigned kAniso[] = {1, 2, 4, 8, 16};
    std::snprintf(label, sizeof label, s_.anisotropy <= 1 ? "Off (the console's)" : "%ux", s_.anisotropy);
    if (ImGui::BeginCombo("Anisotropic filtering", label)) {
        for (unsigned a : kAniso) {
            if (float(a) > limit && a > 1) continue;
            std::snprintf(label, sizeof label, a == 1 ? "Off (the console's)" : "%ux", a);
            if (ImGui::Selectable(label, s_.anisotropy == a)) s_.anisotropy = a;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (limit <= 1.0f) ImGui::TextDisabled("Anisotropic filtering: this GPU doesn't have it.");
    {  // multisampling: the counts the device's colour and depth attachments both have (the renderer keeps to its formats')
        const VkPhysicalDeviceLimits& l = display_.gpu().properties.limits;
        const VkSampleCountFlags counts = l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts;
        std::snprintf(label, sizeof label, s_.msaa <= 1 ? "Off (the console's)" : "%ux", s_.msaa);
        if (ImGui::BeginCombo("Anti-aliasing (MSAA)", label)) {
            for (unsigned n : {1u, 2u, 4u, 8u}) {
                if (n > 1 && !(counts & n)) continue;
                std::snprintf(label, sizeof label, n == 1 ? "Off (the console's)" : "%ux", n);
                if (ImGui::Selectable(label, s_.msaa == n)) s_.msaa = n;
            }
            ImGui::EndCombo();
        }
        if (s_.msaa > 1 && !(counts & s_.msaa)) ImGui::TextDisabled("This GPU hasn't %ux: the most below it is used.", s_.msaa);
        else ImGui::TextDisabled("Smooths polygons' and cut-outs' (leaves, grass) edges; costs GPU time and memory, more at a high resolution.");
    }
    {  // AMD FSR 3: each mode where the render resolution gives the scene it takes twice the console's lines
        static constexpr const char* kFsr3[] = {"Off", "Native (anti-aliasing)", "Quality (1.5x upscaling)", "Balanced (1.7x upscaling)",
                                                "Performance (2x upscaling)"};
        // Use the selected resolution before the renderer adopts it when the menu closes.
#if defined(QILIN_ANDROID)
        const unsigned scale_now = render_scale(s_, 0);
#else
        const unsigned scale_now = s_.scale ? std::min(s_.scale, 8u) : running_scale_;
#endif
        if (ImGui::BeginCombo("AMD FSR 3", kFsr3[unsigned(s_.fsr3)])) {
            for (unsigned m = 0; m < 5; ++m) {
                const unsigned need = fsr3_min_scale(Fsr3(m));
                ImGui::BeginDisabled(scale_now < need);
                if (ImGui::Selectable(kFsr3[m], unsigned(s_.fsr3) == m)) s_.fsr3 = Fsr3(m);
                ImGui::EndDisabled();
                if (scale_now < need) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("(raise internal resolution to %ux for FSR 3)", need);
                }
            }
            ImGui::EndCombo();
        }
        const unsigned need = fsr3_min_scale(s_.fsr3);
        if (s_.fsr3 == Fsr3::off)
            ImGui::TextDisabled("Temporal anti-aliasing and upscaling of the 3D scene, before the effects and the HUD.");
        else if (scale_now < need)
            ImGui::TextDisabled("Raise internal resolution to %ux for FSR 3: until then MSAA is used.", need);
        else if (s_.frame_rate != FrameRate::original && enhance::frame_rate_supported())
            ImGui::TextDisabled("FSR 3 works at the game's own frame rate (60): with pictures between frames, MSAA is used.");
        else
            ImGui::TextDisabled("Temporal anti-aliasing of the 3D scene, before the effects and the HUD, in MSAA's place.");
        if (s_.fsr3 != Fsr3::off) {
            ImGui::Checkbox("FSR 3 frame generation", &s_.fsr3_frame_generation);
            ImGui::SameLine();
            ImGui::TextDisabled("(a frame made between each two; a display of 120 Hz or more)");
        }
    }
    char distance_label[24];
    std::snprintf(distance_label, sizeof distance_label, s_.draw_distance == 1 ? "Original (1x)" : "%ux", s_.draw_distance);
    if (ImGui::BeginCombo("Draw distance", distance_label)) {
        for (const unsigned distance : {1u, 2u, 4u, 8u, 16u}) {
            std::snprintf(distance_label, sizeof distance_label, distance == 1 ? "Original (1x)" : "%ux", distance);
            if (ImGui::Selectable(distance_label, s_.draw_distance == distance)) s_.draw_distance = distance;
        }
        ImGui::EndCombo();
    }
    float lod = float(s_.lod_bias) / 4.0f;
    if (ImGui::SliderFloat("Texture LOD bias", &lod, -2.0f, 2.0f, s_.lod_bias == 0 ? "0 (the game's)" : "%+.2f", ImGuiSliderFlags_AlwaysClamp))
        s_.lod_bias = int(std::lround(lod * 4.0f));
    ImGui::TextDisabled("Below 0: sharper textures in the distance (they may shimmer); above, blurrier.");

    ImGui::SeparatorText("Graphics device");
    const std::string chosen = s_.gpu.empty() ? "The best one" : s_.gpu;
    if (ImGui::BeginCombo("Device", chosen.c_str())) {
        if (ImGui::Selectable("The best one", s_.gpu.empty())) s_.gpu.clear();
        for (const std::string& name : display_.gpu().usable)
            if (ImGui::Selectable(name.c_str(), name == s_.gpu)) s_.gpu = name;
        ImGui::EndCombo();
    }
    ImGui::TextDisabled("In use: %s. A change takes effect the next time the game starts.", display_.device_name().c_str());
    if (const std::string& why = display_.gpu().not_preferred; !why.empty())
        ImGui::TextWrapped("The one chosen isn't in use: %s.", why.c_str());

    ImGui::SeparatorText("Texture packs");
    ImGui::Checkbox("Load texture packs", &s_.texture_load);
    ImGui::SameLine();
    ImGui::BeginDisabled(!s_.texture_load);
    if (ImGui::Button("Reload texture pack")) reload_textures_ = true;
    ImGui::EndDisabled();
    ImGui::TextDisabled("PNG files in textures/load in the data folder (or folders in it), drawn in place of the textures they are named after; packs with Dolphin's names (tex1_...) work too.");
    ImGui::Checkbox("Dump textures", &s_.texture_dump);
    ImGui::TextDisabled("Each texture the game draws saved once to textures/dump, named <hash>_<format>_<width>x<height>.png.");
    ImGui::TextDisabled("Both take effect when the menu closes (loading switched on reads the folder again; Reload reads it again for");
    ImGui::TextDisabled("files added, edited or removed while the game runs).");
}

namespace {
// A card file's time (seconds since 2000-01-01 on the console's calendar) as the menu shows it.
std::string card_time_text(uint32_t seconds) {
    int64_t y = 0;
    unsigned m = 0, d = 0;
    civil_from_days(days_from_civil(2000, 1, 1) + seconds / 86400, y, m, d);
    const uint32_t in_day = seconds % 86400;
    char text[40];
    std::snprintf(text, sizeof text, "%04lld-%02u-%02u %02u:%02u", static_cast<long long>(y), m, d, unsigned(in_day / 3600), unsigned(in_day / 60 % 60));
    return text;
}
// A path typed or pasted in: without the quotes a file manager's "copy as path" puts round it.
std::filesystem::path typed_path(const char* text) {
    std::string t = text;
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
    t.erase(0, t.find_first_not_of(" \t"));
    if (t.size() >= 2 && t.front() == '"' && t.back() == '"') t = t.substr(1, t.size() - 2);
    return qilin::native_path(t);
}
}  // namespace

// The memory cards (card.hpp's manager: the game is parked while the menu is open): each slot's
// saves with their size, time and game; a save exported as a .gci, imported (a .gci, .gcs or .sav),
// or deleted (kept in the save history first); card B put in or taken out. (From Billy Hatcher's.)
void Menu::cards_section_defaults() {
    for (uint32_t slot = 0; slot < 2; ++slot) {
        card_problems_[slot].clear();
        card_saves_[slot] = card_saves(slot, &card_problems_[slot]);
    }
    if (!export_folder_[0]) std::snprintf(export_folder_, sizeof export_folder_, "%s", qilin::utf8_path(card_export_folder()).c_str());
    cards_loaded_ = true;
}

void Menu::cards_section() {
    ImGui::SeparatorText("Memory cards");
    if (!cards_loaded_) cards_section_defaults();
    const auto changed = [&] { cards_loaded_ = false, history_loaded_ = false; };
    const bool busy = !game_parked() || card_busy();  // (LAN play: the game goes on under the menu)
    if (busy) ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "%s",
                                 s_.lan ? "Not while LAN play is on: the game goes on under this menu, and may use the memory card."
                                        : "The game is using the memory card: close the menu a moment to let it finish, then come back.");
    ImGui::BeginDisabled(busy);
    for (uint32_t slot = 0; slot < 2; ++slot) {
        ImGui::PushID(int(slot));
        const char letter = char('A' + slot);
        if (!card_present(slot)) {
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Card %c: not in%s.", letter, slot == 0 ? " (its folder is missing)" : "");
            ImGui::SameLine();
            if (slot == 1 && ImGui::SmallButton("Put card B in")) {
                std::string error;
                card_note_ = set_card_inserted(slot, true, error) ? "Card B is in (the game sees it the next time it looks at the slot)." : "Card B: " + error;
                changed();
            }
            ImGui::PopID();
            continue;
        }
        const auto& saves = card_saves_[slot];
        uint32_t used = 0;
        for (const CardSave& entry : saves) used += entry.blocks;
        const bool open = ImGui::TreeNode("card", "Card %c: %u save%s, %u of 251 blocks free", letter, unsigned(saves.size()), saves.size() == 1 ? "" : "s",
                                          used < kCardBlocks ? kCardBlocks - used : 0u);
        if (slot == 1) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Take card B out")) {
                std::string error;
                card_note_ = set_card_inserted(slot, false, error)
                                 ? "Card B is out: its folder is now " + qilin::utf8_path(card_folder(slot)) + ".removed, kept as it is until it goes back in."
                                 : "Card B: " + error;
                changed();
            }
        }
        if (open) {
            ImGui::TextDisabled("%s", qilin::utf8_path(card_folder(slot)).c_str());
            if (saves.empty()) ImGui::TextDisabled("No saves.");
            if (!saves.empty() && ImGui::BeginTable("saves", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                // The numbers, the time and the buttons as wide as they are, the names sharing the rest: as
                // shares of the width, a narrow window cut the Delete button off (out of reach), the
                // header "Blocks" and the time saved.
                const ImGuiStyle& st = ImGui::GetStyle();
                const float pad = 2 * st.CellPadding.x;
                ImGui::TableSetupColumn("Save", ImGuiTableColumnFlags_WidthStretch, 0.6f);
                ImGui::TableSetupColumn("Blocks", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Blocks").x + pad);
                ImGui::TableSetupColumn("Last saved", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("2004-01-01 12:00").x + pad);
                ImGui::TableSetupColumn("Game", ImGuiTableColumnFlags_WidthStretch, 0.4f);
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed,
                                        ImGui::CalcTextSize("Export").x + ImGui::CalcTextSize("Delete").x + 4 * st.FramePadding.x + st.ItemSpacing.x + pad);
                ImGui::TableHeadersRow();
                for (size_t i = 0; i < saves.size(); ++i) {
                    const CardSave& entry = saves[i];
                    ImGui::PushID(int(i));
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(entry.name.empty() ? "(no name)" : entry.name.c_str());
                    if (!entry.comment.empty()) ImGui::TextDisabled("%s", entry.comment.c_str());
                    if (entry.copy != CardSave::Copy::only) {  // (several files of one save: which is which)
                        ImGui::TextWrapped("%s", qilin::utf8_path(entry.file.filename()).c_str());
                        ImGui::TextWrapped(entry.copy == CardSave::Copy::used ? "The copy the game uses" : "Another copy of the save, not used");
                    }
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", entry.blocks);
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(card_time_text(entry.time).c_str());
                    ImGui::TableNextColumn();
                    if (entry.this_game) ImGui::TextUnformatted("This game");
                    else ImGui::TextDisabled("%s", entry.game.c_str());
                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("Export")) {
                        std::filesystem::path written;
                        std::string error;
                        card_note_ = card_export(entry.file, typed_path(export_folder_), written, error) ? "Exported to " + qilin::utf8_path(written) + "."
                                                                                                         : "Not exported: " + error;
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Delete")) ImGui::OpenPopup("Delete this save?");
                    if (ImGui::BeginPopupModal("Delete this save?", nullptr,
                                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
                        // (Wrapped within the screen: the window sizes itself to its text, which ran past a narrow one's edge.)
                        ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 32.0f, ImGui::GetIO().DisplaySize.x * 0.85f));
                        ImGui::Text("Delete %s (%s) from card %c?", entry.name.c_str(), entry.this_game ? "this game's" : entry.game.c_str(), letter);
                        ImGui::TextUnformatted("A copy is kept in the previous saves (Save recovery, below), to restore it from.");
                        if (entry.copy == CardSave::Copy::used)
                            ImGui::TextUnformatted("The game then uses the other copy of this save on the card.");
                        ImGui::PopTextWrapPos();
                        // (A controller's back button keeps it too, as in the quit question: only the keyboard's Esc did.)
                        if (ImGui::Button("Keep it") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                            ImGui::IsKeyPressed(ImGui::GetIO().ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight, false))
                            ImGui::CloseCurrentPopup();
                        ImGui::SetItemDefaultFocus();
                        ImGui::SameLine();
                        if (ImGui::Button("Delete")) {
                            std::string error;
                            if (card_delete(slot, entry.file, error)) {
                                card_note_ = "Deleted " + entry.name + " from card " + letter + ".";
                                if (entry.this_game) card_restart_offered_ = true;
                            } else {
                                card_note_ = "Not deleted: " + error;
                            }
                            changed();
                            ImGui::CloseCurrentPopup();
                        }
                        ImGui::EndPopup();
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            for (const std::string& problem : card_problems_[slot]) ImGui::TextDisabled("Not read: %s", problem.c_str());
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ImGui::InputText("Export to (a folder)", export_folder_, sizeof export_folder_);
    ImGui::InputText("Import from (a .gci, .gcs or .sav file)", import_path_, sizeof import_path_);
    ImGui::Checkbox("Replace this game's save of the same name (kept in the previous saves first)", &import_replace_);
    for (uint32_t slot = 0; slot < 2; ++slot) {
        if (!card_present(slot)) continue;
        if (slot) ImGui::SameLine();
        char label[32];
        std::snprintf(label, sizeof label, "Import onto card %c", char('A' + slot));
        ImGui::BeginDisabled(!import_path_[0]);
        if (ImGui::Button(label)) {
            std::string said, error;
            if (card_import(slot, typed_path(import_path_), import_replace_, said, error)) {
                card_note_ = said;
                card_restart_offered_ = true;
            } else {
                card_note_ = "Not imported: " + error;
            }
            changed();
        }
        ImGui::EndDisabled();
    }
    ImGui::EndDisabled();
    if (!card_note_.empty()) ImGui::TextWrapped("%s", card_note_.c_str());
    if (card_restart_offered_) {
        // (The game reads its save at its start; until then it plays on with the one it read, and its
        // next save writes that over the change made here: the one written over is in the history.)
        ImGui::TextWrapped("The game reads its save when it starts: restart it to play the changed save, before the game saves again.");
        if (ImGui::Button("Restart the game")) {
            // (The settings first, so the restart keeps them; as for a restore.)
            std::string why;
            s_.fullscreen = display_.fullscreen();
            if (s_.save_allowed && !save_settings_after_others(folder_, s_, &why)) card_note_ = "Settings could not be saved (" + why + "): not restarted.";
            else restart_game();
        }
    }
    ImGui::TextDisabled("Each save is a .gci file in its card's folder, as emulators and card managers keep them. A .gcs or .sav "
                        "put in the folder is made a .gci the next time the game looks at the card (the original kept).");
}

void Menu::game_page() {
    ImGui::SeparatorText("Sound and language");
    int volume = int(s_.volume);
    if (ImGui::SliderInt("Volume", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.volume = unsigned(volume);
    ImGui::Checkbox("Mute when unfocused", &s_.mute_unfocused);
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    ImGui::Checkbox("Pause when another window has the focus", &s_.pause_unfocused);
    ImGui::Checkbox("Pause when the computer sleeps", &s_.pause_asleep);
#elif defined(QILIN_ANDROID)  // (iPadOS holds an app out of the front by itself)
    ImGui::Checkbox("Pause when another app is in front", &s_.pause_unfocused);  // (split screen, the notifications, a call's screen)
#endif
    ImGui::Checkbox("Pause when a playing controller is disconnected", &s_.pause_on_disconnect);
    if (s_.lan) ImGui::TextDisabled("(none of these pauses while LAN play is on: the other players go on)");
    static constexpr const char* kOutputs[] = {"Stereo", "Surround (5.1 from the game's Dolby Surround)", "The device's own (surround where it has six speakers)"};
    int output = int(s_.sound_output);
    if (ImGui::Combo("Sound output (from the next start)", &output, kOutputs, 3)) s_.sound_output = host::SoundOutput(output);
    if (s_.sound_output != host::SoundOutput::stereo)
        ImGui::TextDisabled("For surround, choose Surround in the game's own sound options too.");
    // The playback device: the system's default (followed when it changes: a
    // controller with a headset socket, a streaming app or a monitor can take
    // the default over while the game runs), or one by name.
    if (!sound_devices_loaded_) sound_devices_ = host::AudioOut::playback_devices(), sound_devices_loaded_ = true;
    if (ImGui::BeginCombo("Sound device (from the next start)", s_.sound_device.empty() ? "The system's default" : s_.sound_device.c_str())) {
        if (ImGui::Selectable("The system's default", s_.sound_device.empty())) s_.sound_device.clear();
        for (const std::string& name : sound_devices_)
            if (ImGui::Selectable(name.c_str(), s_.sound_device == name)) s_.sound_device = name;
        ImGui::EndCombo();
    }
    int latency = int(s_.sound_latency_ms);
    if (ImGui::SliderInt("Sound latency (from the next start)", &latency, int(host::AudioOut::kLeastLatencyMs), int(host::AudioOut::kMostLatencyMs),
                         "%d ms", ImGuiSliderFlags_AlwaysClamp))
        s_.sound_latency_ms = unsigned(latency);
    ImGui::TextDisabled("Sound queued ahead of the device: less is closer to the picture; too little for the PC, gaps (the log says).");
    // The disc's own languages (the build's description: the USA disc has English only, the European
    // one five); a saved one it hasn't is read as English (os.cpp's set_console).
    static constexpr const char* kLanguages[] = {"English", "German", "French", "Spanish", "Italian"};
    const qilin::Build* disc = qilin::running_build();
    const unsigned shown = s_.language < 5 && (!disc || disc->offers_language(s_.language)) ? s_.language : 0;
    if (ImGui::BeginCombo("Language (from the next start)", kLanguages[shown])) {
        for (unsigned code = 0; code < 5; ++code)
            if (disc ? disc->offers_language(code) : code == 0)
                if (ImGui::Selectable(kLanguages[code], shown == code)) s_.language = code;
        ImGui::EndCombo();
    }

    ImGui::SeparatorText("The GameCube's own settings (read the next time the game starts)");
    static constexpr const char* kSound[] = {"Mono", "Stereo"};
    int sound = std::clamp(int(s_.sound), 0, 1);
    if (ImGui::Combo("Sound", &sound, kSound, 2)) s_.sound = unsigned(sound);
    if (disc && disc->video == qilin::Video::Pal) {  // a PAL console: 50 or 60 Hz, no progressive scan
        ImGui::Checkbox("60 Hz (EuRGB60; off: 50 Hz)", &s_.eu_rgb60);
        ImGui::TextDisabled("The game starts at this rate without asking, and saves its own choice here; hold B at start-up to be asked.");
    } else {
        ImGui::Checkbox("Progressive scan (480p; off: interlaced)", &s_.progressive);
        ImGui::TextDisabled("The game saves its own choice here when it asks at start-up.");
        ImGui::Checkbox("Component cable plugged in", &s_.component_cable);
        ImGui::TextDisabled(s_.component_cable ? "While it is saved on, the game starts in progressive scan without asking; hold B at start-up to be asked."
                                               : "Without one the game never offers progressive scan and stays interlaced.");
    }

    ImGui::SeparatorText("Disc drive");
    {
        // The cover, as the console's: the game stops and says so while it's open; the disc image
        // may be changed meanwhile (dvd.cpp reads it again when the cover closes).
        const bool open = g_disc_cover_open.load(std::memory_order_relaxed);
        if (ImGui::Button(open ? "Close the disc cover" : "Open the disc cover")) g_disc_cover_open.store(!open, std::memory_order_relaxed);
        ImGui::SameLine();
        ImGui::TextDisabled(open ? "Open: the game waits for it to close." : "Closed.");
    }

    ImGui::SeparatorText("LAN play (from the next start)");
    ImGui::Checkbox("Broadband Adapter fitted", &s_.lan);
    ImGui::TextDisabled("The game then offers LAN play: each console is a copy of the game, on this computer or another on the network.");
    ImGui::BeginDisabled(!s_.lan);
    int port = int(s_.lan_port);
    if (ImGui::InputInt("UDP port", &port, 1, 100)) s_.lan_port = unsigned(std::clamp(port, 1024, 65535));
    ImGui::Checkbox("Find the copies on this network (multicast)", &s_.lan_multicast);
    {
        char peers[256] = {};
        std::snprintf(peers, sizeof peers, "%s", s_.lan_peers.c_str());
        if (ImGui::InputText("Other computers", peers, sizeof peers)) {
            std::vector<std::string> parsed;
            std::string why;
            lan_note_ = lan::parse_peers(peers, parsed, why) ? std::string() : why;
            if (lan_note_.empty()) s_.lan_peers = peers;
        }
        ImGui::TextDisabled("Names or addresses, comma separated, each with :port if it uses another (for a VPN or another network).");
        if (!lan_note_.empty()) ImGui::TextWrapped("Not kept: %s", lan_note_.c_str());
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped("Now: %s", lan_status().c_str());

    cards_section();

    ImGui::SeparatorText("Save recovery");
    ImGui::TextWrapped("The five latest previous copies of each save are kept. Restore restarts the game; the current save is backed up first.");
#if defined(QILIN_ANDROID)
    // (An app can't start its process again: restart_program ends it, and the launcher opens the game again.)
    ImGui::TextWrapped("On Android the game closes for a moment to restore, and opens again with the save restored.");
#endif
    if (ImGui::TreeNode("Previous saves")) {
        if (!history_loaded_ || ImGui::Button("Refresh previous saves")) { save_history_ = save_backups(folder_); history_loaded_ = true; }
        const auto& backups = save_history_;
        if (backups.empty()) ImGui::TextDisabled("No previous saves yet.");
        for (size_t i = 0; i < backups.size(); ++i) {
            ImGui::PushID(int(i));
            ImGui::TextWrapped("%s", backups[i].label.c_str());
            if (ImGui::Button("Restore and restart")) {
                s_.fullscreen = display_.fullscreen();
                // The settings are saved first so the restart keeps them; with saving off this run (mkdd.ini
                // couldn't be read, and is kept as it was) there is nothing to keep, and the restore, which
                // doesn't need them, goes ahead.
                std::string why;
                if (s_.save_allowed && !save_settings_after_others(folder_, s_, &why))
                    restore_note_ = "Settings could not be saved (" + why + "); restore was not queued.";
                else if (request_save_restore(folder_, backups[i].file, restore_note_)) {
                    restore_pending_ = true;
                    restart_game();
                }
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    if (restore_pending_) {
        ImGui::TextUnformatted("A save restore is queued for the next start.");
        if (ImGui::Button("Cancel queued restore") && cancel_save_restore(folder_, restore_note_))
            restore_pending_ = false;
    }
    if (!restore_note_.empty()) ImGui::TextWrapped("%s", restore_note_.c_str());

    ImGui::SeparatorText("Pictures and reports");
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    if (ImGui::Button("Open the data folder")) {
        // (Saves, screenshots, captures, the log and texture packs are all in it.)
        std::string url = "file://";
        const std::u8string generic = folder_.generic_u8string();
        const std::string path(generic.begin(), generic.end());
        if (!path.starts_with('/')) url += '/';
        for (unsigned char c : path) {
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') url += char(c);
            else {
                char hex[4];
                std::snprintf(hex, sizeof hex, "%%%02X", c);
                url += hex;
            }
        }
        if (!SDL_OpenURL(url.c_str())) notify(std::string("The folder couldn't be opened: ") + SDL_GetError() + ". It is " + qilin::utf8_path(folder_));
    }
    ImGui::SameLine();
#else
    if (ImGui::Button("Save a screenshot")) take_screenshot();
    ImGui::SameLine();
#endif
    if (ImGui::Button("Copy details for a report"))
        notify(SDL_SetClipboardText(report_details().c_str()) ? "Copied: paste it into your report." : "The system refused the copy.", kBannerMs);
    ImGui::SeparatorText("About");
    ImGui::TextWrapped("Mario Kart: Double Dash!! QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
                       MKDD_VERSION);
    ImGui::TextWrapped("Graphics: Vulkan. Window, sound and input: SDL3 (zlib). Menu: Dear ImGui (MIT). SMAA (MIT, Jimenez et al.). "
                       "AMD FidelityFX FSR 1 and FSR 3 (MIT).");
    ImGui::TextWrapped("Settings file: %s", qilin::utf8_path(settings_file(folder_)).c_str());
    ImGui::TextWrapped("Saves, screenshots, captures and the pipeline cache: %s", qilin::utf8_path(folder_).c_str());
}

}  // namespace mkdd
