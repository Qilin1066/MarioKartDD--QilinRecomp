// The settings menu (menu.hpp). Runtime code: no std::format.
#include "menu.hpp"

#include <utility>
#include <cmath>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "android_touch.hpp"
#include "boot.hpp"
#include "builds.hpp"
#include "card.hpp"
#include "enhance.hpp"
#include "eth.hpp"
#include "lan.hpp"
#include "lap_book.hpp"
#include "late_input.hpp"
#include "menu_text.hpp"
#include "menu_widgets.hpp"
#include "os.hpp"
#include "save_history.hpp"
#include "race_readouts.hpp"
#include "texture.hpp"
#include "video.hpp"
#include "qilin/host/capture.hpp"
#include "qilin/host/game_mode.hpp"
#include "qilin/host/file_worker.hpp"
#include "qilin/host/image.hpp"
#include "qilin/host/pacing.hpp"
#include "qilin/host/paths.hpp"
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
constexpr uint64_t kPageNoteMs = 6000;  // what a press in the menu came to
constexpr uint64_t kBannerMs = 6000;   // and a capture's file name
constexpr uint64_t kCaptureMs = 6000;  // how long a control waits to be pressed
constexpr uint64_t kRestAfterMs = 700, kRestingMs = 250;  // the open menu, untouched (tick)
constexpr uint64_t kReadoutMs = 125;                      // the F3 readout over the game
constexpr unsigned kCaptureFrames = 4; // F9: this many pictures in a row
constexpr uint32_t kReportPixels = 3840 * 2160;
constexpr uint32_t kScreenshotPixels = 7680 * 4320;
constexpr size_t kScreenshotQueueBytes = size_t{136} << 20;
static_assert(size_t{kReportPixels} * 4 * kCaptureFrames <= host::CaptureFrames::kRawLimit);
static_assert(size_t{kScreenshotPixels} * 4 <= kScreenshotQueueBytes);
constexpr int kReportFileSlot = 2;
#if defined(QILIN_ANDROID)  // (a phone has no F1 or Esc: the game's screen has a Settings button, GameActivity.java)
constexpr const char* kHint = "The Settings button, top right (controller: Back + Start; keyboard: F1 or Esc): settings";
#elif defined(QILIN_IOS)
constexpr const char* kHint = "F1 or Esc (controller: Back + Start): settings";  // (without the touch controls)
#else
constexpr const char* kHint = "F1 or Esc (controller: Back + Start): settings";
#endif
constexpr const char* kTouchHint = "The Menu control, top right (controller: Back + Start; keyboard: F1 or Esc): settings";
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
    if (Menu::forced_scale > 0.0f) return Menu::forced_scale;
    float dpi = SDL_GetWindowDisplayScale(window);
    // ImGui's framebuffer scale already accounts for physical pixels per window coordinate.
    const float density = SDL_GetWindowPixelDensity(window);
    if (std::isfinite(density) && density > 0.0f) dpi /= density;
    if (!std::isfinite(dpi) || dpi <= 0.0f) return 1.0f;
#if defined(QILIN_IOS)
    dpi = std::max(1.0f, dpi);
#endif
    return dpi;
}
// The style at that scale, made again from the start (ScaleAllSizes multiplies what is there).
void scale_style(float dpi, unsigned zoom) {
    ImGuiStyle style;
    if (ui::g_fingers) {  // (some 6 mm tall instead of 3.5)
        style.FramePadding.y = 8.0f, style.ItemSpacing.y = 6.0f;
        style.TouchExtraPadding = ImVec2(0.0f, 2.0f);
    }
    ImGui::StyleColorsDark(&style);
    const float size = 1.25f * float(std::clamp(zoom, kMenuScaleLeast, kMenuScaleMost)) / 100.0f;
    style.ScaleAllSizes(size * dpi);
    style.FontScaleMain = size;
    style.FontScaleDpi = dpi;
    ImGui::GetStyle() = style;
}
// Again when the window has moved to a display with another scale (the menu's own Display
// choice, a drag), its display's scale was changed (the menu was left at the first one's), or the player's size was.
void follow_scale(SDL_Window* window, float& dpi, unsigned& zoom, unsigned asked, bool fingers) {
    if (const float now = menu_scale(window); now != dpi || zoom != asked || std::exchange(ui::g_fingers, fingers) != fingers) dpi = now, zoom = asked, scale_style(now, asked);
}

// A binding as the menu shows it, a key as the keyboard's layout labels it: the settings keep SDL's
// name for the key's place, a US keyboard's label for it (the same place on any layout), so the
// key labelled A on a French keyboard is "Q" and Z on a German one "Y". The layout's label is
// shown where the menu's font has it (Latin-1), else SDL's name.
std::string input_label(const Binding& b, PadStyle style) {
    if (b.kind == Binding::kPad) return tr(pad_label(b.pad, style));
    if (b.kind != Binding::kKey) return tr(binding_label(b).c_str());
    const SDL_Scancode place = SDL_GetScancodeFromName(b.key.c_str());
    const char* label = place == SDL_SCANCODE_UNKNOWN ? nullptr : SDL_GetKeyName(SDL_GetKeyFromScancode(place, SDL_KMOD_NONE, false));
    if (!label || !*label) return binding_label(b);
    for (const char* at = label; *at;)
        if (SDL_StepUTF8(&at, nullptr) > 0xFF) return binding_label(b);
    return label;
}

// How a controller's inputs are printed on it.
PadStyle style_of(uint32_t id) {
    switch (SDL_GetGamepadTypeForID(id)) {
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5: return PadStyle::playstation;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return PadStyle::nintendo;
        case SDL_GAMEPAD_TYPE_GAMECUBE: return PadStyle::gamecube;
        default: return PadStyle::xbox;
    }
}

// Controllers and joysticks the system has whose layout SDL doesn't know: only the log said why one did nothing.
// (Not what is no controller at all: a graphics tablet's or a keyboard's extra device has no stick with buttons.)
std::vector<std::string> unknown_pads() {
    std::vector<std::string> names;
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetJoysticks(&count)) {
        for (int i = 0; i < count; ++i)
            if (const char* name = SDL_GetJoystickNameForID(ids[i]); name && !SDL_IsGamepad(ids[i])) names.emplace_back(name);
        SDL_free(ids);
    }
    return names;
}

// A button that asks first, as one press put back what may have taken a while to set: true once it's confirmed.
bool ask_defaults(const char* button, const char* title, const char* question) {
    if (ui::Button(button)) ui::OpenPopup(title);
    bool yes = false;
    if (ui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        ui::Question(question);
        if (ui::Button("Keep mine")) ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ui::Button("Back to the defaults##yes")) yes = true, ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    return yes;
}

}  // namespace

Menu::Menu(host::Display& display, Settings& settings, std::filesystem::path folder, std::filesystem::path log_file)
    : display_(display), s_(settings), folder_(std::move(folder)), log_file_(std::move(log_file)), started_(settings) {
    speak_settings();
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
    if (!start_vulkan()) return;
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

// What the menu draws with, on the display's device: the constructor's part, and again on a new one.
bool Menu::start_vulkan() {
    host::Gpu& gpu = display_.gpu();
    g_instance = gpu.instance;
    if (!sdl_backend_ || !ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, load)) {
        qilin::rt::log("the settings menu can't start (its SDL or Vulkan side)");
        return false;
    }
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = gpu.instance;
    ii.PhysicalDevice = gpu.physical;
    ii.Device = gpu.device;
    ii.QueueFamily = gpu.family;
    ii.Queue = gpu.queue;
    ii.PipelineCache = display_.pipeline_cache();
    ii.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    ii.MinImageCount = std::max(2u, display_.swap_image_count());
    ii.ImageCount = ii.MinImageCount;
    ii.UseDynamicRendering = true;
    VkFormat format = display_.swap_format();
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
        return false;
    }
    display_.set_overlay([this, format](VkCommandBuffer cb) mutable {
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
    return true;
}
void Menu::device_lost() {
    if (frames_wanted_) finish_capture(CaptureEnd::graphics_lost);
    display_.set_overlay(nullptr);
    if (std::exchange(vulkan_backend_, false)) ImGui_ImplVulkan_Shutdown();
    drawn_ = false, ok_ = false;
}
void Menu::device_renewed() {
    if (!ImGui::GetCurrentContext()) return;  // (no window: there never was one)
    ok_ = start_vulkan();
    if (!ok_ && open_) close();  // (or the game would stay paused under a menu nobody sees)
    built_ms_ = 0;  // (drawn anew at the next tick)
}

void Menu::notify(const std::string& text, uint64_t ms) {
    banner_.say(text, SDL_GetTicks(), ms);
    built_ms_ = 0;  // (shown at the next tick)
}

void Menu::pause_note(const std::string& why) {
    banner_.pause(why);
    built_ms_ = 0;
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
    if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
    save_settings_later(folder_, s_);
}

bool Menu::handle(const void* event) {
    const SDL_Event& e = *static_cast<const SDL_Event*>(event);
    if (e.type == SDL_EVENT_KEY_DOWN) late_input::learn_key(e.key.scancode, e.key.raw);
    if (open_) active_ms_ = SDL_GetTicks();
    if (!ok_) return false;
    if (!open_ && !opening_ && finger(event)) return true;
    const bool lost_focus = e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                            e.type == SDL_EVENT_DID_ENTER_BACKGROUND;
    if (lost_focus) {
        menu_shortcut_.clear();
        preview_input_.clear();
        if (touch_shown_) touch_.clear(), touch_changed_ = true, android_touch::cancel_input();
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
        const uint64_t now = SDL_GetTicks();
        const uint64_t event_at = e.gbutton.timestamp ? SDL_NS_TO_MS(e.gbutton.timestamp) : now;
        pad_shortcut = menu_shortcut_.button(e.gbutton.which, e.gbutton.button == SDL_GAMEPAD_BUTTON_START,
                                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, open_,
                                             display_.focused() && !peek_ && !preview_input_.waiting() && capture_ < 0 && !wait_release_ && !testing_,
                                             event_at, now);
    }
    if (capture_ >= 0 && lost_focus) {
        end_capture(0);
        notify("Binding cancelled: the window lost focus.", kPageNoteMs);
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
            } else if (name && *name && !key_reserved(name)) {
                bind({Binding::kKey, 0, name});
            } else if (name && *name) {
                notify(filled("{0} belongs to the program: press another key.", name), kPageNoteMs);
            }
        }
        return true;
    }
    const bool shown = open_ || opening_;
    switch (e.type) {
        case SDL_EVENT_DROP_FILE:
            if (e.drop.data && drop_save(e.drop.data)) return true;
            break;
        case SDL_EVENT_KEY_DOWN:
            // Give an active editor or popup the first chance to handle Escape.
            if (e.key.key == SDLK_ESCAPE && open_ &&
                (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))) break;
            if (!e.key.repeat && (e.key.key == SDLK_F1 || e.key.key == SDLK_ESCAPE)) {
                toggle();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F3) {  // the frame-time readout, kept in the settings
                toggle_frame_times();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F9) {  // a capture of the next frames, for a report
                if (qilin::host::file_writes().pending_in(kReportFileSlot)) {
                    notify("The previous report capture is still being saved.", kBannerMs);
                } else if (!frames_wanted_) {
                    capture_name_ = host::capture_archive_name();
                    frames_wanted_ = kCaptureFrames, frames_.clear();
                    capture_last_frame_ms_ = capture_last_picture_ms_ = SDL_GetTicks();
                    capture_read_failures_ = 0;
                }
                return true;
            }
            // F12: a screenshot, unless the player has made it a control (it isn't kept for the program).
            if (!e.key.repeat && e.key.scancode == SDL_SCANCODE_F12) {
                const auto f12 = [](const Binding& b) { return b.kind == Binding::kKey && SDL_GetScancodeFromName(b.key.c_str()) == SDL_SCANCODE_F12; };
                bool bound = std::any_of(s_.reset.begin(), s_.reset.end(), f12) || std::any_of(s_.mute.begin(), s_.mute.end(), f12);
                for (const auto& list : s_.hotkeys) bound = bound || std::any_of(list.begin(), list.end(), f12);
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
    // (A key held since before the menu or a question came up only repeats: ImGui would take that for a new press, and
    // answer. It makes its own repeats of the keys it has seen pressed.)
    const bool repeated = e.type == SDL_EVENT_KEY_DOWN && e.key.repeat;
    if (!repeated && !sync_backend && (open_ || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED))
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

// The language set, or the first of the system's that the menu has.
void Menu::speak_settings() { speak_for(s_.menu_language); }
void speak_for(const std::string& menu_language) {
    speak(menu_language);
    if (menu_language != "auto") return;
    int count = 0;
    SDL_Locale** wanted = SDL_GetPreferredLocales(&count);
    for (int i = 0; wanted && i < count; ++i) {
        const std::string_view name = wanted[i]->language ? wanted[i]->language : "";
        speak(name);
        if (name.starts_with(spoken())) break;
    }
    SDL_free(wanted);
}

void Menu::toggle() {
    if (open_ || opening_) {
        close();
        return;
    }
    history_loaded_ = false, cards_loaded_ = false;
    restore_file_.clear();
    opening_ = true;
    request_pause(true);  // the game parks at its next retrace; tick() opens then
}

// A save dragged onto the window: the menu comes up at its memory cards with the file filled in, for the player to say
// which card. (It is not put on one by itself: it may replace a save.)
bool Menu::drop_save(const char* path) {
    const std::filesystem::path file = qilin::native_path(path);
    std::string extension = qilin::utf8_path(file.extension());
    for (char& c : extension) c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
    if ((extension != ".gci" && extension != ".gcs" && extension != ".sav") || std::strlen(path) >= sizeof import_path_) return false;
    if (capture_ >= 0) end_capture(0);
    if (!open_ && !opening_) toggle();
    ImGui::ClearActiveID();  // (a field being typed in writes its own text back)
    std::snprintf(import_path_, sizeof import_path_, "%s", path);
    card_note_ = filled("{0} is ready: choose the card to import it onto.", qilin::utf8_path(file.filename()));
    turn_to_ = 2, show_cards_ = true, arranging_ = false;
    return true;
}

void Menu::close() {
    if (open_) save();
    if (open_) ImGui::SetWindowFocus(nullptr);
    open_ = opening_ = peek_ = arranging_ = false;
    preview_input_.clear();
    capture_ = -1;
    testing_ = false;  // (left on, it kept a controller from opening the menu again)
    test_end_since_ = 0;
    test_end_pad_ = 0;
    drawn_ = false;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
    wait_release_ = false;
    request_pause(false);
}

// An input presses one control: a key or the mouse one in all (the keyboard
// is everybody's), a pad's input one of its player's. The reset button's pad
// and the mute's inputs are any controller's, so they leave every player's controls.
void Menu::begin_capture(int control) {
    capture_ = control;
    capture_until_ = SDL_GetTicks() + kCaptureMs;
    capture_pad_ = -1;
    capture_pad_id_ = capture_pad_revision_ = 0;
    if (control < kCaptureReset) {
        const auto& controller = s_.players[player_].controller;
        if (!controller.empty() && controller != "none") capture_pad_ = static_cast<int>(player_);
    }
    if (capture_pad_ >= 0) {
        const auto pad = display_.pad_state(capture_pad_);
        capture_pad_id_ = pad.id, capture_pad_revision_ = pad.mapping_revision;
    }
    capture_held_ = capture_buttons();
    wait_release_ = false;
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
        notify("Binding cancelled: the window lost focus.", kPageNoteMs);
        return false;
    }
    if (SDL_GetTicks() >= capture_until_) {
        end_capture(0);
        notify("Nothing was pressed: unchanged.", kPageNoteMs);
        return false;
    }
    if (capture_pad_ >= 0) {
        const auto pad = display_.pad_state(capture_pad_);
        if (capture_pad_id_ && (!pad.connected || pad.id != capture_pad_id_ || pad.mapping_revision != capture_pad_revision_)) {
            end_capture(capture_buttons());
            notify("Binding cancelled: the controller changed.", kPageNoteMs);
            return false;
        }
        if (pad.connected && !capture_pad_id_) {
            capture_pad_id_ = pad.id, capture_pad_revision_ = pad.mapping_revision;
            capture_held_ = capture_buttons();
        }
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

std::vector<Binding>& Menu::shared_controls(int which) {
    return which == kCaptureReset ? s_.reset : which == kCaptureMute ? s_.mute : s_.hotkeys[which - kCaptureHotkey];
}
constexpr const char* kSharedControls[] = {"Reset (console button)", "Sound off and on"};
const char* Menu::shared_label(int which) {
    return which < kCaptureHotkey ? kSharedControls[which - kCaptureReset] : hotkey_label(unsigned(which - kCaptureHotkey));
}

void Menu::bind(const Binding& b) {
    const bool everybodys = capture_ >= kCaptureReset;
    const PadStyle style = style_of(display_.pad_state(int(player_)).id);
    for (unsigned p = 0; p < kPlayers; ++p) {
        if (b.kind == Binding::kPad && p != player_ && !everybodys) continue;
        for (unsigned c = 0; c < kControlCount; ++c) {
            auto& list = s_.players[p].controls[c];
            if (!std::erase(list, b)) continue;
            if (p != player_ || int(c) != capture_) {
                const std::string control = tr(control_label(Control(c)));
                notify(filled("{0} moved here from {1}.", input_label(b, style), p == player_ ? control : filled("{0} (player {1})", control, std::to_string(p + 1))), kPageNoteMs);
            }
        }
    }
    for (int which = kCaptureReset; which < kCaptureEnd; ++which)
        if (std::erase(shared_controls(which), b) && capture_ != which)
            notify(filled("{0} moved here from {1}.", input_label(b, style), tr(shared_label(which))), kPageNoteMs);
    (everybodys ? shared_controls(capture_) : s_.players[player_].controls[capture_]).push_back(b);
    controls_changed_ = true;
    uint32_t release_buttons = 0;
    if (b.kind == Binding::kPad) release_buttons = b.pad;
    if (b.kind == Binding::kMouse) release_buttons = b.pad ? b.pad : host::kPadClick;
    end_capture(release_buttons);
}

bool Menu::left_alone() const { return open_ && SDL_GetTicks() - active_ms_ > 10'000; }

void Menu::tick() {
    if (!ok_) return;
    // SDL's ImGui backend shows the cursor again at every NewFrame: not while it is hidden for resting.
    if (display_.cursor_hidden()) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    else ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    for (const std::string& note : qilin::host::file_writes().take_notes()) banner_.enqueue(reason(note));  // (a write that failed, a capture made)
    if (banner_.show_next(SDL_GetTicks(), kBannerMs)) built_ms_ = 0;
    restart_when_saved();
    if (opening_ && game_parked()) {
        opening_ = false, open_ = true, hint_until_ = 0;
        active_ms_ = SDL_GetTicks();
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
            const auto ended = open_ ? CaptureEnd::settings_open : now - capture_last_frame_ms_ >= 1000
                                                                  ? CaptureEnd::stalled : CaptureEnd::unreadable;
            finish_capture(ended);
        }
    }
    built_ = false;
    if (open_) {
        // Untouched for a while the menu is built again four times a second only (a controller plugged
        // in, a note's end); its last drawing stays. Drawn at the display's rate all the time it was open,
        // it kept a phone or handheld as busy as the game does.
        const uint64_t now = SDL_GetTicks();
        const bool busy = testing_ || capture_ >= 0 || wait_release_ || quit_ || close_asked_ || frames_wanted_ || focus_next_ || !drawn_ ||
                          display_.buttons_for_menu() != 0 || SDL_GetMouseState(nullptr, nullptr) != 0;
        if (busy) active_ms_ = now;
        if (now - active_ms_ > kRestAfterMs && now - built_ms_ < kRestingMs) return;
        built_ = true, built_ms_ = now;
        follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, zoom_, s_.menu_scale, fingers());
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        if (!display_.focused() || peek_ || preview_input_.waiting())
            ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ImGui::NewFrame();
        if (arranging_) draw_arranging();
        else if (!peek_) draw_menu();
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
    const bool hint = SDL_GetTicks() < hint_until_ || banner_.any(SDL_GetTicks());
    follow_touch();
    const bool readouts = race_readouts_shown();
    if (hint || s_.performance_overlay || touch_shown_ || readouts) {
        if (!overlay_due(hint, readouts)) return;  // (the last drawing is shown again: display.set_overlay)
        follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, zoom_, s_.menu_scale, fingers());
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        if (!display_.focused() || peek_ || preview_input_.waiting())
            ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ImGui::NewFrame();
        if (touch_shown_) draw_touch(false);
        touch_changed_ = false;
        if (hint) draw_hint();
        if (s_.performance_overlay) draw_frame_times();
        if (readouts) draw_race_readouts();
        ImGui::Render();
        drawn_ = true;
        return;
    }
    drawn_ = false;
}

// Whether what lies over the running game is built anew: its lines change once a second and its graph
// is read by eye, so not for each picture (it was: every pass, with the slowest frames of twenty
// seconds sorted out each time). At once when it comes, changes, or the window does.
bool Menu::overlay_due(bool hint, bool readouts) {
    const uint64_t now = SDL_GetTicks();
    int w = 0, h = 0;
    if (auto* window = static_cast<SDL_Window*>(display_.sdl_window())) SDL_GetWindowSizeInPixels(window, &w, &h);
    const bool same = drawn_ && !touch_changed_ && hint == built_hint_ && w == built_w_ && h == built_h_ && zoom_ == s_.menu_scale;
    if (readouts != built_readouts_) built_ms_ = 0, built_readouts_ = readouts;
    if (readouts && now - built_ms_ >= 50) {  // (read while driving: what is pressed now, not a second ago)
        built_ms_ = now, built_hint_ = hint, built_w_ = w, built_h_ = h;
        return true;
    }
    if (same && built_ms_ != 0 && (now - built_ms_ < (s_.performance_overlay ? kReadoutMs : 1000) || (!hint && !s_.performance_overlay))) return false;
    built_ms_ = now, built_hint_ = hint, built_w_ = w, built_h_ = h;
    return true;
}

void Menu::lap(const laps::Event& e) {
    if (!book_) book_ = laps::load_book(folder_);
    const uint32_t best = e.lap ? book_->best_lap(e.course, e.level) : book_->best_race(e.course, e.level, e.laps.size());
    if (e.lap) book_->add_lap(e);
    else {
        book_->add(e);
        laps::append(folder_, e);
        qilin::rt::log("race: %s", laps::line_of(e, "over").c_str());
        times_loaded_ = false;
    }
    if (!s_.lap_times || e.players != 1) return;
    std::string time = laps::time_text(e.ms);
    if (best != 0) {
        char apart[32];
        const uint32_t off = e.ms < best ? best - e.ms : e.ms - best;
        std::snprintf(apart, sizeof apart, "  (%c%u.%03u)", e.ms < best ? '-' : '+', off / 1000, off % 1000);
        time += apart;
    }
    const bool record = best != 0 && e.ms < best;
    if (e.lap) notify(filled(record ? "Lap {0}: {1}, your best here" : "Lap {0}: {1}", std::to_string(e.lap), time), 4000);
    else notify(filled(record ? "The race: {0}, your best here" : "The race: {0}", time), 8000);
}

bool Menu::race_readouts_shown() const {
    return (s_.speedometer != Speedometer::off || s_.show_inputs) && readouts::g_driving.load(std::memory_order_relaxed) &&
           readouts::g_views.load(std::memory_order_acquire) != 0;
}
// Each view's speed and what its player presses, in a row at the middle of its lower edge: the kart is above it, and
// the game's own parts are at the sides.
void Menu::draw_race_readouts() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const unsigned views = readouts::g_views.load(std::memory_order_acquire);
    const readouts::Area whole = readouts::picture(vp->Size.x, vp->Size.y, enhance::shown_aspect());
    constexpr ImU32 kInk = IM_COL32(255, 255, 255, 235), kBack = IM_COL32(0, 0, 0, 120), kOff = IM_COL32(255, 255, 255, 70), kOn = IM_COL32(255, 196, 40, 245);
    for (unsigned i = 0; i < views && i < 4; ++i) {
        const readouts::Area v = readouts::view(whole, views, i);
        const float size = std::clamp(v.h * 0.045f, 9.0f, 60.0f), pad = size * 0.35f;
        char speed[24] = {};
        const float kmh = readouts::g_kmh[i].load(std::memory_order_relaxed);
        const bool miles = s_.speedometer == Speedometer::mph;
        if (s_.speedometer != Speedometer::off && kmh >= 0) std::snprintf(speed, sizeof speed, "%d %s", readouts::shown_speed(kmh, miles), miles ? "mph" : "km/h");
        // (As wide as it gets: the row doesn't move about as the numbers change.)
        const float speed_w = speed[0] ? font->CalcTextSizeA(size, 1e9f, 0, miles ? "000 mph" : "000 km/h").x : 0;
        const GcPad p = readouts::unpacked(readouts::g_pressed[i].load(std::memory_order_relaxed));
        static constexpr struct { const char* name; uint16_t bits; } kKeys[] = {{"A", kGcA}, {"B", kGcB}, {"X", uint16_t(kGcX | kGcY)}, {"Z", kGcZ}, {"L", kGcL}, {"R", kGcR}};
        const bool inputs = s_.show_inputs && p.connected;
        const float ring = size * 0.62f, inputs_w = inputs ? ring * 2 + pad + float(std::size(kKeys)) * size : 0;
        const float w = speed_w + inputs_w + (speed_w > 0 && inputs_w > 0 ? pad * 2 : 0);
        if (w <= 0) continue;
        float x = vp->Pos.x + v.x + (v.w - w) / 2;
        const float y = vp->Pos.y + v.y + v.h - size * 2.1f;
        draw->AddRectFilled(ImVec2(x - pad, y - pad), ImVec2(x + w + pad, y + size + pad), kBack, size * 0.4f);
        if (inputs) {
            const ImVec2 middle(x + ring, y + size / 2);
            draw->AddCircle(middle, ring, kOff, 0, std::max(size * 0.08f, 1.0f));
            draw->AddCircleFilled(ImVec2(middle.x + std::clamp(float(p.stick_x) / 100.0f, -1.0f, 1.0f) * ring * 0.7f, middle.y - std::clamp(float(p.stick_y) / 100.0f, -1.0f, 1.0f) * ring * 0.7f),
                                  ring * 0.35f, p.stick_x || p.stick_y ? kOn : kInk);
            x += ring * 2 + pad;
            for (const auto& key : kKeys) {
                const float own = font->CalcTextSizeA(size, 1e9f, 0, key.name).x;
                draw->AddText(font, size, ImVec2(x + (size - own) / 2, y), p.buttons & key.bits ? kOn : kOff, key.name);
                x += size;
            }
            x += pad * 2;
        }
        if (speed[0]) draw->AddText(font, size, ImVec2(x + speed_w - font->CalcTextSizeA(size, 1e9f, 0, speed).x, y), kInk, speed);
    }
}

bool Menu::frame_times_shown() const { return s_.performance_overlay && !s_.overlay_short; }
void Menu::toggle_frame_times() {
    s_.performance_overlay = !s_.performance_overlay, built_ms_ = 0;
    save();  // (with the window's full screen as it is now, not as last saved)
}
void Menu::hotkey(unsigned which) {
    switch (which) {
        case kHotMenu: return request_toggle();
        case kHotScreenshot: return request_screenshot();
        case kHotFrameTimes: return toggle_frame_times();
        case kHotOriginal:
            set_original_display(s_, !s_.enhanced_display);
            notify(s_.enhanced_display ? "The original picture" : "Your own picture settings", 3000);
            break;
        case kHotHud:
            s_.hud_hidden = !s_.hud_hidden;
            notify(s_.hud_hidden ? "No HUD while driving" : "The HUD is back", 2000);
            break;
        case kHotLouder:
        case kHotQuieter:
            s_.volume = which == kHotLouder ? std::min(s_.volume + 10, 100u) : s_.volume - std::min(s_.volume, 10u);
            s_.muted = false;
            notify_volume(s_.volume);
            break;
        default: return;
    }
    save_settings_later(folder_, s_);
}
void Menu::notify_battery(unsigned player, int percent) {
    notify(filled("Player {0}'s controller: battery {1}%.", std::to_string(player + 1), std::to_string(percent)), 8000);
}
void Menu::notify_volume(unsigned percent) { notify(filled("Volume {0}%", std::to_string(percent)), 2000); }

void Menu::frame_shown() {
    if (!ok_ || !frames_wanted_) return;
    capture_last_frame_ms_ = SDL_GetTicks();
    if (!take_capture_frame()) {
        ++capture_read_failures_;
        return;
    }
    capture_last_picture_ms_ = SDL_GetTicks();
    if (--frames_wanted_ == 0) finish_capture();
}

bool Menu::take_capture_frame() try {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba = display_.capture(w, h, kReportPixels);
    // Kept as read back: the PNG is made on the file thread with the archive (capture.hpp's CaptureFrames).
    const host::CaptureFrames::Kept kept = frames_.add(std::move(rgba), w, h);
    if (kept == host::CaptureFrames::Kept::first_encoded)
        qilin::rt::log("capture: the pictures are large: the rest are made into PNGs as they are taken (%zu MB kept raw)",
                       frames_.raw_bytes() >> 20);
    return kept != host::CaptureFrames::Kept::none;
} catch (const std::bad_alloc&) {
    return false;
}

// captures/capture-<date>-<time>.tar in the data folder: the pictures, the
// log so far, the settings, and what the program knows of the machine.
void Menu::finish_pending_capture() {
    if (!frames_wanted_) return;
    finish_capture(CaptureEnd::closing);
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

void Menu::finish_capture(CaptureEnd ended) try {
    frames_wanted_ = 0;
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
    switch (ended) {
        case CaptureEnd::complete: break;
        case CaptureEnd::closing: info += "capture ended when the game closed\n"; break;
        case CaptureEnd::settings_open: info += "capture ended while settings paused the game\n"; break;
        case CaptureEnd::stalled: info += "capture ended after a second without a newly displayed frame\n"; break;
        case CaptureEnd::unreadable: info += "capture ended after a second without a readable frame\n"; break;
        case CaptureEnd::graphics_lost: info += "capture ended when the graphics device was lost\n"; break;
    }
    info += "game frames so far: " + std::to_string(frame_count()) + "\n";
    info += "frames requested: " + std::to_string(kCaptureFrames) + "\n";
    if (capture_read_failures_) info += "failed frame readbacks: " + std::to_string(capture_read_failures_) + "\n";
    Settings report_settings = s_;
    report_settings.lan_peers.clear();
    report_settings.sound_device.clear();
    report_settings.monitor.clear();
    for (auto& player : report_settings.players)
        if (player.controller != "none") player.controller.clear();
    qilin::host::file_writes().post([folder = folder_, log = log_file_, name = std::move(capture_name_),
                                     frames = std::exchange(frames_, {}), ini = settings_text(report_settings),
                                     text = std::move(info)]() mutable -> std::string {
        const std::filesystem::path dir = folder / "captures";
        std::error_code ec;
        std::filesystem::create_directories(qilin::rt::storage_path(dir), ec);  // (a long path on Windows, as the archive is opened)
        if (ec) qilin::rt::log("capture: the folder %s can't be made: %s", qilin::utf8_path(dir).c_str(), ec.message().c_str());
        const std::filesystem::path file = dir / (name + ".tar");
        host::TarWriter tar(file);
        const size_t read_back = frames.size();
        const size_t saved = frames.write_pngs(tar, name);
        text += "frames captured: " + std::to_string(saved) + "\n";
        if (saved < read_back) text += "frames omitted during encoding: " + std::to_string(read_back - saved) + "\n";
        tar.add_text(name + "/mkdd.ini", ini);
        if (!log.empty()) qilin::rt::flush_log();
        if (log.empty() || !tar.add_text_file(name + "/mkdd.log", log)) text += "the current game log was unavailable\n";
        tar.add_text(name + "/info.txt", text);
        const bool ok = tar.close();
        const auto where = qilin::utf8_path(file);
        const auto banner = !ok ? filled("The capture couldn't be written to {0}", where)
                           : saved == 0 ? filled("Report saved without pictures: {0}", where)
                           : saved < kCaptureFrames ? filled("Pictures saved: {0}. Partial report: {1}", std::to_string(saved), where)
                           : filled("Captured for a report: {0}", where);
        qilin::rt::log("%s", banner.c_str());
        return banner;
    }, kReportFileSlot);
} catch (const std::bad_alloc&) {
    frames_.clear();
    notify("There was not enough memory to save the report.", kBannerMs);
}

// F12: the last picture as it is shown (the settings' passes and look; not the menu over it), as a PNG in
// screenshots/ in the data folder, named by the time. Taken here; encoded and written (synced) on the
// file thread, as the game goes on.
void Menu::take_screenshot() try {
    if (qilin::host::file_writes().waiting() >= 8) {  // (each holds its picture, 33 MB at 4K, until the disk has taken it)
        notify("The disk is still busy with the last screenshots: try again in a moment.", kBannerMs);
        return;
    }
    uint32_t w = 0, h = 0;
    auto rgba = display_.capture(w, h, kScreenshotPixels);
    if (rgba.empty() || size_t{w} * h * 4 != rgba.size()) {
        if (w && h) notify("There was not enough memory to save the screenshot.", kBannerMs);
        else notify("No picture to save yet.", kBannerMs);
        return;
    }
    char stamp[32] = "unknown";
    const std::time_t now = std::time(nullptr);
    if (const std::tm* local = std::localtime(&now)) std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", local);
    const size_t bytes = rgba.capacity();
    const bool queued = qilin::host::file_writes().post_bounded([folder = folder_, base = std::string("mkdd-") + stamp, w, h,
                                                               picture = std::move(rgba)]() mutable -> std::string {
        // Opaque whatever the window's format kept in its alpha: a viewer showed a picture with a
        // transparent alpha as a checkerboard.
        for (size_t i = 3; i < picture.size(); i += 4) picture[i] = 255;
        const std::filesystem::path dir = folder / "screenshots";
        std::error_code ec;
        std::filesystem::create_directories(qilin::rt::storage_path(dir), ec);
        if (ec) {
            const auto banner = filled("The screenshot couldn't be saved to {0}: {1}", qilin::utf8_path(dir), ec.message());
            qilin::rt::log("%s", banner.c_str());
            return banner;
        }
        std::string error;
        for (int n = 1; n < 100; ++n) {
            const std::filesystem::path file = dir / ((n == 1 ? base : base + "-" + std::to_string(n)) + ".png");
            const host::NewPng made = host::save_new_png(file, w, h, picture.data(), error);
            if (made == host::NewPng::kept || made == host::NewPng::occupied) continue;
            std::string banner = made == host::NewPng::written ? filled("Screenshot: {0}", qilin::utf8_path(file))
                                                               : filled("The screenshot couldn't be saved to {0}: {1}", qilin::utf8_path(file), error);
            qilin::rt::log("%s", banner.c_str());
            return banner;
        }
        return tr("The screenshot couldn't be saved: too many in this second.");
    }, bytes, kScreenshotQueueBytes);
    if (!queued) notify("The disk is still busy with the last screenshots: try again in a moment.", kBannerMs);
} catch (const std::bad_alloc&) {
    notify("There was not enough memory to save the screenshot.", kBannerMs);
}

// F3: how evenly frames reach the screen, top left. The lows are the frame
// rates of the slowest 1% and 0.1% of frames over the last 20 s.
void Menu::draw_frame_times() {
    const host::FrameTimes& t = display_.frame_times();
    const host::FrameTimes::Summary s = t.summary();
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(ImVec2(at.x + ImGui::GetFontSize() * 0.5f, at.y + ImGui::GetFontSize() * 0.5f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##frame times", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    if (s.frames == 0) {
        ui::TextUnformatted("frame times: waiting for frames");
    } else {
        ui::Text("%.1f fps  %.2f ms", s.fps, s.average_ms);
    }
    if (s_.overlay_short) {
        ImGui::End();
        return;
    }
    if (s.frames != 0) {
        ui::Text("1%% low %.1f  0.1%% low %.1f", s.low1_fps, s.low01_fps);
        ui::Text("worst %.1f ms", s.worst_ms);
        // The game draws 59.94 frames a second, as on the console; a faster
        // display shows each one more than once, with less wait before it's seen.
        const double hz = mkdd::g_display_hz.load(std::memory_order_relaxed);
        if (hz > 0) {
            const double field_hz = vi_field_hz();
            const host::RetraceRate r = host::retrace_rate(uint32_t(std::lround(hz * 1000.0)), 1000, s_.vsync, s_.variable_refresh, field_hz);
            if (r.locked && r.every >= 2) ui::Text("display %.0f Hz: each frame shown %u times", hz, r.every);
            else if (!r.locked && s_.vsync && !s_.variable_refresh)
                ui::Text("display %.1f Hz: not a multiple of %s (uneven)", hz, field_hz < 55 ? "50" : "59.94");
            else ui::Text("display %.0f Hz", hz);
        }
        std::array<float, 240> samples;
        const auto recent = t.recent(samples);
        ImGui::PlotLines("##ft", recent.data(), int(recent.size()), 0, nullptr, 0.0f, 50.0f, ImVec2(ImGui::GetFontSize() * 15.0f, ImGui::GetFontSize() * 3.0f));
    }
    for (const std::string& line : frame_details_) ui::TextUnformatted(line.c_str());
    ImGui::End();
}

// ---- Touch controls (an iPad's; a handheld's or tablet's by the setting)

namespace {
[[maybe_unused]] bool phone_or_tablet() {
#if defined(QILIN_IOS)
    return true;
#else
    return false;
#endif
}
}  // namespace

// Each pass with the game running: whether they are shown, where, and what they are told of the race.
void Menu::follow_touch() {
#if !defined(QILIN_ANDROID)  // (the app draws its own: TouchControls.java)
    const bool shown = s_.touch == TouchControls::on || (s_.touch == TouchControls::automatic && phone_or_tablet() && display_.controllers().empty());
    if (shown != touch_shown_) {
        touch_shown_ = shown, touch_changed_ = true;
        touch_as_.clear();
        android_touch::configure(shown);
        android_touch::set_resumed(shown);
    }
    if (!shown) return;
    lay_out_touch();
    if (touch_.driving(android_touch::driving())) touch_changed_ = true;
#endif
}

// Laid out anew when the screen, its scale or the settings have changed.
void Menu::lay_out_touch() {
    auto* window = static_cast<SDL_Window*>(display_.sdl_window());
    int w = 0, h = 0;
    SDL_Rect safe{};
    if (!window || !SDL_GetWindowSize(window, &w, &h)) return;
    if (!SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) safe = {0, 0, w, h};
    const float dpi = menu_scale(window);
    char shape[96];
    std::snprintf(shape, sizeof shape, "%d %d %d %d %d %u ", safe.x, safe.y, safe.w, safe.h, int(dpi * 100.0f), s_.touch_size);
    if (touch_as_.starts_with(shape) && touch_as_.compare(std::strlen(shape), std::string::npos, s_.touch_places) == 0) return;
    touch_as_ = shape + s_.touch_places;
    touch_.arrange(float(safe.x), float(safe.y), float(safe.w), float(safe.h), dpi, s_.touch_size, s_.touch_places);
    touch_changed_ = true;
}

bool Menu::finger(const void* event) {
    const SDL_Event& e = *static_cast<const SDL_Event*>(event);
    if (!touch_shown_ || e.type < SDL_EVENT_FINGER_DOWN || e.type > SDL_EVENT_FINGER_CANCELED) return false;
    int w = 0, h = 0;
    SDL_GetWindowSize(static_cast<SDL_Window*>(display_.sdl_window()), &w, &h);
    const float x = e.tfinger.x * float(w), y = e.tfinger.y * float(h);
    const uint64_t id = e.tfinger.fingerID;
    bool ours = false;
    switch (e.type) {
        case SDL_EVENT_FINGER_DOWN: ours = touch_.down(id, x, y); break;
        case SDL_EVENT_FINGER_MOTION: ours = touch_.move(id, x, y); break;
        default: {
            const bool on_menu = touch_.pressed(TouchLayout::kMenu);
            const unsigned control = touch_.up(id);
            ours = control != TouchLayout::kControls;
            if (control == TouchLayout::kMenu && on_menu && e.type == SDL_EVENT_FINGER_UP) toggle();
        }
    }
    if (!ours) return false;
    // (To the game first; PADRead takes it from there. The drawing follows with the next picture.)
    android_touch::set_input(touch_.buttons(), touch_.stick_x(), touch_.stick_y());
    touch_changed_ = true;
    return true;
}

// `whole`: every control, as they are while being arranged.
void Menu::draw_touch(bool whole) {
    ImDrawList* list = ImGui::GetBackgroundDrawList();
    const float k = touch_.scale(), strength = whole ? 1.0f : float(s_.touch_opacity) / 100.0f;
    const auto colour = [strength](int r, int g, int b, int a) { return IM_COL32(r, g, b, int(float(a) * strength)); };
    for (unsigned c = 0; c < TouchLayout::kControls; ++c) {
        if (!whole && !touch_.shown(c)) continue;
        const TouchLayout::Place& p = touch_.at(c);
        const ImVec2 centre(p.x, p.y);
        const bool lit = whole ? moving_ == c : c != TouchLayout::kSteer && touch_.pressed(c);
        list->AddCircleFilled(centre, p.radius, lit ? colour(70, 145, 110, 215) : c == TouchLayout::kDrift ? colour(35, 48, 65, 185) : colour(24, 28, 35, 145));
        list->AddCircle(centre, p.radius, colour(240, 240, 245, 210), 0, 1.5f * k);
        if (c == TouchLayout::kSteer && !whole) {
            const float reach = p.radius / 100.0f;
            list->AddCircleFilled(ImVec2(p.x + float(touch_.stick_x()) * reach, p.y - float(touch_.stick_y()) * reach), 25.0f * k, colour(220, 225, 235, 200));
            continue;
        }
        const char* text = tr(TouchLayout::kNames[c]);
        ImFont* font = ImGui::GetFont();
        float size = p.radius * 0.6f;
        ImVec2 room = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        if (room.x > p.radius * 1.6f) size *= p.radius * 1.6f / room.x, room = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        list->AddText(font, size, ImVec2(p.x - room.x / 2, p.y - room.y / 2), colour(240, 240, 245, 230), text);
    }
}

// The controls moved by a finger or the mouse, over the paused game.
void Menu::draw_arranging() {
    lay_out_touch();
    const ImGuiIO& io = ImGui::GetIO();
    draw_touch(true);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.12f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::Begin("##arranging", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ui::TextUnformatted("Drag each control to where your thumb is.");
    if (ui::Button("Done")) arranging_ = false;
    ImGui::SameLine();
    if (ui::Button("All back to their usual places")) s_.touch_places.clear();
    ImGui::End();
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) moving_ = TouchLayout::kControls;
    if (!io.WantCaptureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        moving_ = touch_.find(io.MousePos.x, io.MousePos.y);
        if (moving_ != TouchLayout::kControls) grab_x_ = touch_.at(moving_).x - io.MousePos.x, grab_y_ = touch_.at(moving_).y - io.MousePos.y;
    } else if (moving_ != TouchLayout::kControls && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        s_.touch_places = touch_.places_with(s_.touch_places, moving_, io.MousePos.x + grab_x_, io.MousePos.y + grab_y_);
    }
}

void Menu::touch_section() {
#if !defined(QILIN_ANDROID)
    ui::SeparatorText("Touch controls");
    static constexpr const char* kTouch[] = {"Automatic", "On", "Off"};
    int touch = int(s_.touch);
    if (ui::Combo("Shown over the game", &touch, kTouch, 3)) s_.touch = TouchControls(touch);
    ui::TextDisabled("For a touch screen, playing the first port; the kart accelerates by itself. Automatic: on an iPad or iPhone without a controller.");
    if (s_.touch == TouchControls::off) return;
    int size = int(s_.touch_size), strength = int(s_.touch_opacity);
    if (ui::SliderInt("Their size", &size, int(kTouchSizeLeast), int(kTouchSizeMost), "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.touch_size = unsigned(size);
    if (ui::SliderInt("Their strength", &strength, 20, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.touch_opacity = unsigned(strength);
    if (ui::Button("Arrange the touch controls...")) arranging_ = true, moving_ = TouchLayout::kControls;
#endif
}

// A finger moving up or down scrolls the page, whatever it began on (sliders move sideways): there is
// no scroll bar or wheel for it, so the lower half of each page was out of its reach.
void Menu::scroll_by_finger() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.MouseSource != ImGuiMouseSource_TouchScreen || !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        scrolling_ = false;
        return;
    }
    const ImVec2 moved = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
    if (!scrolling_ && std::fabs(moved.y) > ImGui::GetFontSize() && std::fabs(moved.y) > 1.5f * std::fabs(moved.x) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        scrolling_ = true;
        ImGui::ClearActiveID();  // (the button under it isn't pressed as it lifts)
    }
    if (scrolling_) ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
}

// What each player's controller does now: which of the game's controls it presses, its sticks and battery.
// Meanwhile the controllers don't move in the menu (A closed the test, Start the menu): B held for a second ends it, or
// the keyboard, the mouse or a finger.
void Menu::live_input() {
    constexpr uint64_t kEndMs = 1000;
    const auto now = SDL_GetTicks();
    uint32_t holding = 0;
    for (unsigned p = 0; p < kPlayers; ++p) {
        const auto pad = display_.pad_state(int(p));
        if (!pad.connected || !(display_.pad_buttons_for_menu(int(p)) & host::kPadB)) continue;
        if (!holding || pad.id == test_end_pad_) holding = pad.id;
    }
    if (holding != test_end_pad_) test_end_pad_ = holding, test_end_since_ = now;
    if (test_end_pad_ && now - test_end_since_ >= kEndMs) {
        ImGui::SetNextItemOpen(false);
        test_end_pad_ = 0;
    }
    if (!ui::TreeNode("Test the controllers")) {
        test_end_pad_ = 0;
        return;
    }
    for (unsigned p = 0; p < kPlayers; ++p) {
        if (!display_.pad_connected(int(p))) continue;
        host::PadState pad = display_.pad_state(int(p));
        const uint32_t down = display_.pad_buttons_for_menu(int(p));
        testing_ = true;
        int charge = -1;
        SDL_PowerState power = SDL_POWERSTATE_UNKNOWN;
        if (SDL_Gamepad* g = SDL_GetGamepadFromID(pad.id)) power = SDL_GetGamepadPowerInfo(g, &charge);
        ImGui::Text("%s: %s", filled("Player {0}", std::to_string(p + 1)).c_str(), display_.player_controller_name(int(p)).c_str());
        if (charge >= 0 && power != SDL_POWERSTATE_NO_BATTERY) {
            ImGui::SameLine();
            ui::TextDisabled(power == SDL_POWERSTATE_CHARGING ? "battery %d%%, charging" : "battery %d%%", charge);
        }
        std::string pressed;
        for (unsigned c = 0; c < kControlCount; ++c)
            for (const Binding& b : s_.players[p].controls[c])
                if (b.kind == Binding::kPad && (down & b.pad)) {
                    pressed += std::string(pressed.empty() ? "" : ", ") + tr(control_label(Control(c)));
                    break;
                }
        ImGui::TextUnformatted(pressed.empty() ? "-" : pressed.c_str());
        // The sticks with their dead zone, the triggers as bars.
        const float r = ImGui::GetFontSize() * 2.0f;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImDrawList* list = ImGui::GetWindowDrawList();
        const ImU32 rim = ImGui::GetColorU32(ImGuiCol_TextDisabled), mark = ImGui::GetColorU32(ImGuiCol_CheckMark);
        const float xs[] = {pad.lx, pad.rx}, ys[] = {pad.ly, pad.ry}, ts[] = {pad.lt, pad.rt};
        for (int i = 0; i < 2; ++i) {
            const ImVec2 centre(at.x + r + float(i) * r * 2.5f, at.y + r);
            list->AddCircle(centre, r, rim);
            list->AddCircle(centre, r * float(s_.stick_deadzone) / 100.0f, rim);
            if (s_.stick_range < 100) list->AddCircle(centre, r * float(s_.stick_range) / 100.0f, rim);
            list->AddCircleFilled(ImVec2(centre.x + xs[i] * r, centre.y - ys[i] * r), r * 0.12f, mark);
            const ImVec2 low(at.x + r * 5.2f + float(i) * r * 0.7f, at.y + 2 * r);
            list->AddRectFilled(ImVec2(low.x, low.y - 2 * r * ts[i]), ImVec2(low.x + r * 0.45f, low.y), mark);
            list->AddRect(ImVec2(low.x, at.y), ImVec2(low.x + r * 0.45f, low.y), rim);
        }
        ImGui::Dummy(ImVec2(r * 7.0f, 2 * r));
        ui::TextDisabled("A stick resting outside the inner ring drifts: raise the dead zone.");
        ImGui::TextUnformatted(filled("Hold {0} for a second to end the test.", input_label({Binding::kPad, host::kPadB, {}}, style_of(pad.id))).c_str());
    }
    ImGui::TreePop();
}

void Menu::draw_hint() {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    const float pad = ImGui::GetFontSize() * 0.75f;
    // (Bottom left; in a race at the top in the middle, as the game's lap counter is in that corner; with the touch controls there, between the thumbs instead: it lay over the stick and Start.)
    if (touch_shown_) ImGui::SetNextWindowPos(ImVec2(at.x + size.x * 0.5f, at.y + size.y * 0.62f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    else if (readouts::g_driving.load(std::memory_order_relaxed)) ImGui::SetNextWindowPos(ImVec2(at.x + size.x * 0.5f, at.y + pad), ImGuiCond_Always, ImVec2(0.5f, 0));
    else ImGui::SetNextWindowPos(ImVec2(at.x + pad, at.y + size.y - pad), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    // (Wrapped: a file's path is longer than a phone's screen.)
    ImGui::PushTextWrapPos(size.x * (touch_shown_ ? 0.5f : 0.9f));
    const char* const note = banner_.note(SDL_GetTicks());
    if (*note) ui::TextUnformatted(note);
    if (*banner_.paused()) ui::TextUnformatted(banner_.paused());
    else if (!*note) ui::TextUnformatted(touch_shown_ ? kTouchHint : kHint);
    ImGui::PopTextWrapPos();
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
    if (std::exchange(focus_next_, false)) {
        ImGui::SetNextWindowFocus();
        ImGui::SetNavCursorVisible(true);  // (the first press of a controller's A or Enter counts: a hidden highlight takes none)
    }
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    scroll_by_finger();
    ImGui::AlignTextToFramePadding();
    ui::TextUnformatted("Mario Kart: Double Dash!! - settings (the game is paused)");
    // Close and Quit, top right on every page, as in the other recomps.
    const ImGuiStyle& st = ImGui::GetStyle();
    const float buttons = ui::CalcTextSize("Close (Esc)").x + ui::CalcTextSize("Quit the game").x +
                          4 * st.FramePadding.x + st.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float offset = available - buttons;
    if (offset >= ImGui::GetItemRectMax().x - ImGui::GetCursorScreenPos().x + st.ItemSpacing.x)
        ImGui::SameLine(ImGui::GetCursorPosX() + offset);
    if (ui::Button("Close (Esc)")) close_asked_ = true;  // tick() closes it, once the frame is built
    if (available >= buttons) ImGui::SameLine();
    if (ui::Button("Quit the game")) ui::OpenPopup("Quit the game?");
    quit_popup();
    ImGui::Separator();
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
    // LB and RB turn the pages: with a controller the tabs were a whole page's climb away.
    int turn_to = std::exchange(turn_to_, -1);
    if (capture_ < 0 && !testing_ && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
        const int step = int(ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) - int(ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false));
        if (step) turn_to = (page_ + step + 3) % 3;
    }
    testing_ = false;  // (live_input says so again)
    const auto turned = [&](int page) { return page == turn_to ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None; };
    if (ImGui::BeginTabBar("pages")) {
        if (ui::BeginTabItem("Controls", turned(0))) {
            page_ = 0;
            controls_page();
            ImGui::EndTabItem();
        }
        if (ui::BeginTabItem("Display", turned(1))) {
            page_ = 1;
            display_page();
            ImGui::EndTabItem();
        }
        if (ui::BeginTabItem("Game", turned(2))) {
            page_ = 2;
            game_page();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    if (capture_ < 0 && !wait_release_) {
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags = testing_ ? io.ConfigFlags & ~ImGuiConfigFlags_NavEnableGamepad : io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad;
    }
    ImGui::PopItemWidth();
    ImGui::End();
    draw_page_note(at, size);
}

// What there is to say while the menu is open, over its lower edge: it stood after the page's last line, out of sight
// below a long page's end, so a key that moved or a file that couldn't be written was never read of.
void Menu::draw_page_note(const ImVec2& at, const ImVec2& size) {
    const char* const note = banner_.note(SDL_GetTicks());
    if (!*note) return;
    const float pad = ImGui::GetFontSize() * 0.5f;
    ImGui::SetNextWindowPos(ImVec2(at.x + size.x * 0.5f, at.y + size.y - pad), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowBgAlpha(1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
    ImGui::Begin("##page note", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_Tooltip);
    ImGui::PushTextWrapPos(size.x * 0.9f);
    ui::TextUnformatted(note);
    ImGui::PopTextWrapPos();
    ImGui::End();
    ImGui::PopStyleColor();
}

// Quit asks first: beside Close, one slip of a click (or a controller's press) ended the race.
void Menu::quit_popup() {
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ui::BeginPopupModal("Quit the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ui::Question("Quit the game? A race or cup under way is lost; what the game has saved is kept.");
    if (ui::Button("Keep playing")) ImGui::CloseCurrentPopup();
    if (ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    if (ui::Button("Quit")) quit_ = true, ImGui::CloseCurrentPopup();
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
    ui::SeparatorText("Controllers");
    const auto devices = display_.controllers();
    if (devices.empty()) ui::TextDisabled("None connected: the keyboard plays the first controller port.");
    for (const auto& device : devices) ImGui::BulletText("%s", device.name.c_str());
    // (Read every two seconds: a system file on Linux, nothing elsewhere.)
    if (const auto now = std::chrono::steady_clock::now(); refused_read_ == std::chrono::steady_clock::time_point{} || now - refused_read_ > std::chrono::seconds(2))
        refused_pads_ = host::refused_pads(), refused_read_ = now, unknown_pads_ = unknown_pads();
    for (const std::string& name : unknown_pads_)
        ui::TextWrapped("%s is connected, but the layout of its buttons isn't known: a line for it in a gamecontrollerdb.txt beside the program makes it playable.", name.c_str());
    for (const std::string& name : refused_pads_)
        ui::TextWrapped("%s is connected, but this user may not read it: install your distribution's steam-devices package (its udev rules) and connect it again.",
                           name.c_str());
    // The four ports: who plays each.
    if (ImGui::BeginTable("ports", 4, ImGuiTableFlags_SizingStretchProp)) {
        const ImGuiStyle& st = ImGui::GetStyle();
        const float box = ImGui::GetFrameHeight() + st.ItemInnerSpacing.x;
        ui::TableSetupColumn("Port", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize(filled("Player {0}", "4").c_str()).x);
        ui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthStretch, 0.40f);
        ui::TableSetupColumn("Now", ImGuiTableColumnFlags_WidthStretch, 0.33f);
        ui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, box + std::max(ui::CalcTextSize("Rumble").x, ui::CalcTextSize("Wheel").x));
        for (unsigned p = 0; p < kPlayers; ++p) {
            Player& pl = s_.players[p];
            ImGui::PushID(int(p));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ui::Text("Player %u", p + 1);
            ImGui::TableNextColumn();
            std::string preview = pl.controller.empty() ? "Automatic" : pl.controller == "none" ? "None" : "Saved controller (disconnected)";
            for (const auto& device : devices)
                if (device.key == pl.controller) preview = device.name;
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ui::BeginCombo("##controller", preview.c_str())) {
                if (ui::Selectable("Automatic", pl.controller.empty())) pl.controller.clear();
                if (ui::Selectable("None", pl.controller == "none")) pl.controller = "none";
                for (const auto& device : devices) {
                    bool taken = false;  // somebody else's by name
                    for (unsigned o = 0; o < kPlayers; ++o) taken = taken || (o != p && s_.players[o].controller == device.key);
                    ImGui::PushID(int(device.id));
                    ImGui::BeginDisabled(taken);
                    if (ui::Selectable(device.name.c_str(), pl.controller == device.key)) pl.controller = device.key;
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
            if (pad) ui::TextWrapped("%s%s", display_.player_controller_name(int(p)).c_str(), keys ? tr(" + keyboard") : "");
            else ui::TextDisabled(keys ? "The keyboard" : "Not connected");
            ImGui::TableNextColumn();
            ui::Checkbox("Rumble", &pl.rumble);
            // The steering wheel: the game's own wheel support (pad.cpp), from the next time the
            // game looks at the port (a new race or menu).
            if (ui::Checkbox("Wheel", &pl.wheel)) controls_changed_ = true;  // (its pedals: fit_controls)
            if (ImGui::IsItemHovered())
                ui::SetTooltip("The port holds the Logitech Speed Force wheel: the stick steers, A and B are the pedals, "
                                  "L and R the paddles; the wheel's force feedback is the rumble.");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ui::Button("Reset automatic player order")) display_.reset_player_order();
    if (s_.players[0].controller.empty()) {
        // (With one keyboard and one controller both played the first port, and no word of how to be two.)
        if (ui::Button("Keyboard for player 1, controllers for the others")) s_.players[0].controller = "none";
    } else if (s_.players[0].controller == "none") {
        if (ui::Button("Controllers from player 1 on")) s_.players[0].controller.clear();
    }
    {
        std::array<std::string, host::kPlayerPlaces> chosen;
        for (unsigned p = 0; p < kPlayers; ++p) chosen[p] = s_.players[p].controller;
        display_.set_player_controllers(chosen);
    }
    ui::TextDisabled("Automatic: press a controller button to join (%d joined). New controllers fill vacant ports. "
                     "A port with keyboard bindings stays connected.", display_.joined_pads());
    const auto percent = [](const char* text, unsigned& value, int lo, int hi) {
        int v = int(value);
        if (ui::SliderInt(text, &v, lo, hi, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v);
    };
    percent("Stick dead zone", s_.stick_deadzone, 0, 50);
    percent("Stick all the way at", s_.stick_range, int(kStickRangeLeast), 100);
    if (ImGui::IsItemHovered()) ui::SetTooltip("Less for a worn stick that no longer gets to its edge: the kart then steers fully again.");
    percent("Gentler near the middle", s_.stick_curve, 0, 100);
    if (ImGui::IsItemHovered()) ui::SetTooltip("Small movements of a stick steer less, for finer corrections. All the way stays all the way.");
    {
        int ramp = int(s_.key_ramp_ms);
        if (ui::SliderInt("Keys and D-pad steer gradually", &ramp, 0, int(kKeyRampMost), ramp ? "%d ms" : tr("Off"), ImGuiSliderFlags_AlwaysClamp))
            s_.key_ramp_ms = unsigned(ramp) / 10 * 10;
        if (ImGui::IsItemHovered()) ui::SetTooltip("In a race, how long a key or the D-pad takes to steer all the way: a short press steers a little.");
    }
    percent("Trigger click (where L and R press)", s_.trigger_threshold, 5, 95);
    percent("Stick press threshold (a stick bound to a button)", s_.stick_threshold, 5, 95);
    percent("Rumble strength", s_.rumble_strength, 0, 100);
    ImGui::SameLine();
    if (ui::Button("Try it")) display_.try_rumble(s_.rumble_strength);
#if defined(QILIN_ANDROID)
    ui::Checkbox("The phone rumbles too (playing by touch)", &s_.phone_rumble);
#endif
    display_.set_input_thresholds(s_.stick_threshold, s_.trigger_threshold);

    live_input();
    touch_section();

    ui::SeparatorText("The GameCube controller's controls");
    for (unsigned p = 0; p < kPlayers; ++p) {
        if (p) ImGui::SameLine();
        char name[48];
        std::snprintf(name, sizeof name, tr("Player %u"), p + 1);
        ImGui::BeginDisabled(capture_ >= 0);
        if (ui::RadioButton(name, player_ == p)) player_ = p;
        ImGui::EndDisabled();
    }
    if (ui::Checkbox("The D-pad steers", &s_.players[player_].dpad_steers)) controls_changed_ = true;
    if (ImGui::IsItemHovered()) ui::SetTooltip("In place of its own buttons. An arcade stick's lever, and the D-pad of a controller without a stick, always do.");
    ui::Checkbox("The kart accelerates by itself", &s_.players[player_].accelerates);
    if (ImGui::IsItemHovered()) ui::SetTooltip("While a race is driven, as if A were held. B brakes and reverses as ever.");
    ui::Checkbox("Tilting the controller steers", &s_.players[player_].tilt_steers);
    if (ImGui::IsItemHovered()) ui::SetTooltip("In a race, held like a steering wheel or flat. The stick still steers too, and the menus are its own.");
    if (s_.players[player_].tilt_steers) {
        int full = int(s_.tilt_full);
        if (ui::SliderInt("Tilted all the way at", &full, int(kTiltLeast), int(kTiltMost), "%d°", ImGuiSliderFlags_AlwaysClamp)) s_.tilt_full = unsigned(full);
        if (display_.pad_connected(int(player_)) && !display_.has_tilt(int(player_)))
            ui::TextDisabled("This player's controller has no motion sensor.");
    }
    {
        int strength = int(s_.players[player_].rumble_strength);
        if (ui::SliderInt("This player's rumble", &strength, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.players[player_].rumble_strength = unsigned(strength);
        int dead = int(s_.players[player_].more_dead_zone);
        if (ui::SliderInt("More dead zone for this player", &dead, 0, 40, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.players[player_].more_dead_zone = unsigned(dead), controls_changed_ = true;
        if (ImGui::IsItemHovered()) ui::SetTooltip("For a worn controller whose stick doesn't come back to its middle: the kart pulls to one side. The others keep their precise sticks.");
    }
    // Another player's buttons taken over: those of a controller only, as a key presses one control in all.
    if (ui::BeginCombo("Take the buttons of", "...")) {
        for (unsigned p = 0; p < kPlayers; ++p)
            if (p != player_ && ImGui::Selectable(filled("Player {0}", std::to_string(p + 1)).c_str())) copy_buttons(s_, p, player_), controls_changed_ = true;
        ImGui::EndCombo();
    }
    auto& controls = s_.players[player_].controls;
    // (As wide as its button: a share of a narrow window cut it off.)
    const float add_width = ui::CalcTextSize("Add").x + 2 * ImGui::GetStyle().FramePadding.x;
    const PadStyle style = style_of(display_.pad_state(int(player_)).id);
    if (ImGui::BeginTable("bindings", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ui::TableSetupColumn("Pressed by (click one to remove it)", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        ui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, add_width);
        ImGui::TableHeadersRow();
        for (unsigned c = 0; c < kControlCount; ++c) {
            ImGui::PushID(int(c));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ui::TextWrapped("%s", tr(control_label(Control(c))));
            ImGui::TableNextColumn();
            if (capture_ == int(c)) {
                const uint64_t left = capture_until_ > SDL_GetTicks() ? (capture_until_ - SDL_GetTicks() + 999) / 1000 : 0;
                ui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Press a key, a pad's button, stick or trigger, or click... (Esc: cancel, %u s)",
                                   unsigned(left));
            } else {
                auto& list = controls[c];
                if (list.empty()) ui::TextDisabled("unused");
                for (size_t i = 0; i < list.size(); ++i) {
                    ImGui::PushID(int(i));
                    if (i) ImGui::SameLine();
                    if (ui::plain_button(input_label(list[i], style).c_str(), true)) {
                        list.erase(list.begin() + std::ptrdiff_t(i));
                        controls_changed_ = true;
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(capture_ >= 0);
            if (ui::SmallButton("Add")) {
                begin_capture(int(c));
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    // The console's reset button, the mute and the program's own, everybody's.
    if (ImGui::BeginTable("console", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ui::TableSetupColumn("Console", ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ui::TableSetupColumn("Pressed by", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        ui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, add_width);
        for (int which = kCaptureReset; which < kCaptureEnd; ++which) {
            std::vector<Binding>& list = shared_controls(which);
            ImGui::PushID(which);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ui::TextWrapped("%s", tr(shared_label(which)));
            ImGui::TableNextColumn();
            if (capture_ == which) {
                const uint64_t left = capture_until_ > SDL_GetTicks() ? (capture_until_ - SDL_GetTicks() + 999) / 1000 : 0;
                ui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Press a key, any pad's button, or click... (Esc: cancel, %u s)", unsigned(left));
            } else {
                if (list.empty()) ui::TextDisabled("unused");
                for (size_t i = 0; i < list.size(); ++i) {
                    ImGui::PushID(int(i) + 1000);
                    if (i) ImGui::SameLine();
                    if (ui::plain_button(input_label(list[i], style).c_str(), true)) {
                        list.erase(list.begin() + std::ptrdiff_t(i));
                        controls_changed_ = true;
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(capture_ >= 0);
            if (ui::SmallButton("Add")) begin_capture(which);
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ask_defaults("Back to the defaults", "Back to the defaults?", "Put every control of this player back to its default inputs? The ones set are lost.")) {
        // (Keys the first player's defaults name leave whoever had them: a key presses one control.)
        default_controls(s_, player_);
        // The reset button too: a default (Return is Start) left on it as well would reset the game at a press.
        for (int which = kCaptureReset; which < kCaptureEnd; ++which)
            std::erase_if(shared_controls(which), [&](const Binding& b) {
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
    }
    ui::TextWrapped("Pad inputs are the player's own controller's, by an Xbox pad's names; by default its buttons are the GameCube's by "
                       "position (pad X is B, pad B is X), a shoulder button is Z and the triggers are L and R. A stick or trigger on the "
                       "sticks, L or R is analogue; a key or button there presses all the way. A key presses one control.");
    ui::TextWrapped("Reset is the console's button: held while pressed, and the game's own reset follows (back to its start; a race "
                       "or cup being played is lost). Unused by default for that reason.");
    ui::TextDisabled("F1 or Esc (controller: Back + Start): this menu. F3: frame times. F9: capture frames for a report. F12: a screenshot. F11 or Alt+Enter: full screen.");
}

void Menu::display_page() {
    bool original = bool(s_.enhanced_display);
    if (ui::Checkbox("Original", &original)) set_original_display(s_, original);
    if (original) {
        ui::TextWrapped("Resume the game to compare. Untick Original to use your display settings.");
        return;
    }
    {
        ImGui::AlignTextToFramePadding();
        ui::TextUnformatted("Presets:");
        ImGui::SameLine();
        if (ui::Button("Low-end")) apply_preset(s_, Preset::low_end);
        ImGui::SameLine();
        if (ui::Button("Balanced")) apply_preset(s_, Preset::balanced);
        ImGui::SameLine();
        if (ui::Button("Desktop")) apply_preset(s_, Preset::desktop);
        ImGui::SameLine();
        if (ui::Button("Least delay")) least_delay(s_);
        ImGui::SameLine();
        if (ask_defaults("Picture back to the defaults", "Picture back to the defaults?",
                         "Put every picture setting back to its default?\nThe window, the display, the graphics device and the texture packs stay."))
            picture_defaults(s_);
        ui::TextDisabled("Low-end: 1x, the console's shape and frame rate. Desktop: auto resolution, 16x filtering, 4x MSAA, the screen's shape, "
                            "the display's frame rate.");
        ui::TextDisabled("Balanced: as Desktop, but 2x, 4x filtering and 2x MSAA.");
        ui::TextDisabled("Least delay: no vsync (may tear), no generated frames, and never more than one frame waiting for the display.");
    }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // mobile: the whole screen, always
    ui::SeparatorText("Window");
    bool full = qilin::host::steam_game_mode() ? s_.fullscreen : display_.fullscreen();
    if (ui::Checkbox("Full screen (F11 or Alt+Enter)", &full)) {
        if (qilin::host::steam_game_mode() || display_.set_fullscreen(full)) s_.fullscreen = full;
    }
    {
        const std::string current = s_.monitor.empty() ? "The main display" : s_.monitor;
        if (ui::BeginCombo("Display", current.c_str())) {
            if (ui::Selectable("The main display", s_.monitor.empty())) {
                if (display_.move_to("")) s_.monitor.clear();
            }
            const std::vector<std::string> names = display_.monitors();
            for (size_t i = 0; i < names.size(); ++i) {
                ImGui::PushID(int(i));
                if (ui::Selectable(names[i].c_str(), names[i] == s_.monitor)) {
                    if (display_.move_to(names[i])) s_.monitor = names[i];
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
#endif

    ui::SeparatorText("Picture");
    char text[160];
    {
        // The picture's shape: the game's cameras would widen to it (enhance.hpp).
        struct Shape {
            unsigned w, h;
            const char* name;
        };
        static constexpr Shape kShapes[] = {
            {0, 0, "Auto (the screen's shape)"}, {4, 3, "4:3 (the original)"}, {16, 10, "16:10"},
            {16, 9, "16:9"}, {21, 9, "21:9 ultrawide"}, {32, 9, "32:9 super ultrawide"},
        };
        const bool can = enhance::aspect_supported();
        std::string current = std::to_string(s_.aspect_w) + ":" + std::to_string(s_.aspect_h);
        for (const Shape& k : kShapes)
            if (k.w == s_.aspect_w && k.h == s_.aspect_h) current = k.name;
        ImGui::BeginDisabled(!can);
        if (ui::BeginCombo("Aspect ratio", current.c_str())) {
            for (const Shape& k : kShapes)
                if (ui::Selectable(k.name, k.w == s_.aspect_w && k.h == s_.aspect_h)) s_.aspect_w = k.w, s_.aspect_h = k.h;
            ImGui::EndCombo();
        }
        // A shape of the player's own (taken once it is one the settings know: from 4:3 to 4:1).
        if (ui::TreeNode("Another shape")) {
            if (!ImGui::IsAnyItemActive()) own_shape_[0] = int(s_.aspect_w ? s_.aspect_w : 16), own_shape_[1] = int(s_.aspect_h ? s_.aspect_h : 9);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
            if (ui::InputInt2("Width and height", own_shape_) && good_aspect(own_shape_[0], own_shape_[1]))
                s_.aspect_w = unsigned(own_shape_[0]), s_.aspect_h = unsigned(own_shape_[1]);
            if (!good_aspect(own_shape_[0], own_shape_[1])) ui::TextDisabled("From 4:3 to 4:1.");
            ImGui::TreePop();
        }
        static constexpr const char* kHud[] = {"At the screen's edges", "In the middle 4:3 (as on a 4:3 TV)", "Stretched (as the game draws it)"};
        int hud = int(s_.hud);
        if (ui::Combo("HUD (wider than 4:3)", &hud, kHud, 3)) s_.hud = Hud(hud);
        ImGui::EndDisabled();
        ui::TextDisabled(can ? "(wider: more at the sides)" : kNeedsAspect);
        // The HUD moved in from the screen's edges (hud.hpp's insets), as in the other Qilin recomps.
        static constexpr const char* kPlacement[] = {"Original", "Custom"};
        int placement = int(s_.hud_placement);
        if (ui::Combo("HUD placement", &placement, kPlacement, 2)) s_.hud_placement = HudPlacement(placement);
        if (s_.hud_placement == HudPlacement::custom) {
            int x = int(s_.hud_inset_x), y = int(s_.hud_inset_y);
            if (ui::SliderInt("Horizontal inset", &x, 0, int(kHudInsetMost), "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_x = unsigned(x);
            if (ui::SliderInt("Vertical inset", &y, 0, int(kHudInsetMost), "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_y = unsigned(y);
        }
        int hud_size = int(s_.hud_size);
        if (ui::SliderInt("HUD size", &hud_size, int(kHudSizeLeast), 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_size = unsigned(hud_size);
        ui::Checkbox("No HUD while driving", &s_.hud_hidden);
        if (ImGui::IsItemHovered()) ui::SetTooltip("The place, the lap, the time, the items and the map aren't drawn while you drive. Paused, and after the finish, they are there.");
        {
            static constexpr const char* kSpeeds[] = {"Off", "km/h", "mph"};
            int speed = int(s_.speedometer);
            if (ui::Combo("Speedometer", &speed, kSpeeds, 3)) s_.speedometer = Speedometer(speed);
            ui::Checkbox("Show what is pressed", &s_.show_inputs);
            if (ImGui::IsItemHovered()) ui::SetTooltip("While driving, at the lower edge of each player's picture: the stick and the buttons, as the game gets them.");
            int view = int(s_.camera_view);
            if (ui::SliderInt("Field of view in races", &view, int(kCameraViewLeast), int(kCameraViewMost), "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.camera_view = unsigned(view);
            if (ImGui::IsItemHovered()) ui::SetTooltip("More takes in more of the course around the kart, and everything is smaller and seems faster. 100% is the game's own.");
            ui::Checkbox("All karts in full detail", &s_.whole_karts);
            if (ImGui::IsItemHovered()) ui::SetTooltip("The game draws karts and drivers far off with plainer models. A little more work for the graphics card, most in split screen.");
        }
        if (ui::Button("Reset to original")) s_.hud_placement = HudPlacement::original, s_.hud_inset_x = s_.hud_inset_y = 0, s_.hud_size = 100, s_.hud_hidden = false;
        ui::TextDisabled("Parts at the sides move in by the horizontal inset, and those also at the top or bottom by the vertical one; "
                            "the middle stays. In play only: menus and movies keep the game's own layout.");
    }
    {
        // The render resolution, with the size it gives.
        const auto name = [&](unsigned k) -> const char* {
            if (k == 0) {
#if defined(QILIN_ANDROID)
                return tr("Auto (1x)");
#else
                std::snprintf(text, sizeof text, tr("Auto (the window's size: %ux now)"), running_scale_);
                return text;
#endif
            }
            std::snprintf(text, sizeof text, k == 1 ? tr("%ux, %ux%u (the original)") : "%ux, %ux%u", k, 640 * k, 480 * k);
            return text;
        };
        const std::string current = name(std::min(s_.scale, 8u));
        if (ui::BeginCombo("Render resolution", current.c_str())) {
            for (unsigned k = 0; k <= 8; ++k)
                if (ui::Selectable(name(k), s_.scale == k)) s_.scale = k;
            ImGui::EndCombo();
        }
        if (scale_down_) ui::TextDisabled("Auto draws at less than the window's size for now: this device's GPU couldn't keep up. Choose a size to keep it.");
        if (columns_off_)
            ui::TextDisabled(low_end_ ? "Auto has halved the picture's columns for a low-end GPU (below); they come back when it has room. 1x keeps them all."
                                      : "Auto has halved the picture's columns for now: this device's GPU couldn't keep up. 1x keeps them all.");
        // A low-end GPU (gpu_load.hpp, phone.hpp): starts with what it would likely give up.
        const char* const low_end_names[] = {low_end_auto_ ? tr("Auto (this device's: on)") : tr("Auto (this device's: off)"), "On", "Off"};
        int low_end = int(s_.low_end_gpu);
        if (ui::Combo("Low-end GPU", &low_end, low_end_names, 3)) s_.low_end_gpu = LowEndGpu(low_end);
        ui::TextDisabled("On: half the columns of a wide picture (with Auto resolution) and no pictures between frames from the start,\n"
                         "each back when the GPU's times show room. Auto is on for small phone GPUs (Mali-G52 and the like) and\n"
                         "phones with 4 GB of memory or less, never on a computer.");
        ui::Checkbox("Keep the game's speed when the GPU can't keep up", &s_.keep_speed);
        ui::TextDisabled("Some pictures are left out then, only as many as needed. Off: every picture is drawn, and the game runs slower.");
#if !defined(QILIN_ANDROID)
        ui::TextDisabled(s_.scale == 0 ? "Auto follows the window's height. The GPU's work grows with the square."
                                          : "The GPU's work grows with the square: 4x is 16 times the pixels of 1x.");
#endif
    }
    int mode = int(s_.scaling);
    ui::RadioButton("Whole multiples (sharpest)", &mode, int(host::Scaling::integer));
    ImGui::SameLine();
    ui::RadioButton("Fit (keeps its shape)", &mode, int(host::Scaling::fit));
    ImGui::SameLine();
    ui::RadioButton("Fill the window", &mode, int(host::Scaling::stretch));
    s_.scaling = host::Scaling(mode);
    ui::Checkbox("Soft bars in place of black ones", &s_.soft_bars);
    if (ImGui::IsItemHovered()) ui::SetTooltip("Where the picture doesn't fill the window (the menus and movies are 4:3), it is shown there again, out of focus and dark.");
    ui::Checkbox("SMAA anti-aliasing", &s_.smaa);
    ImGui::SameLine();
    ui::TextDisabled("(smooths jagged edges; with a higher render resolution, smoother still)");
    ImGui::BeginDisabled(!display_.fsr_available());
    ui::Checkbox("AMD FSR 1 upscaling", &s_.fsr);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ui::TextDisabled(!display_.fsr_available()                    ? "(this graphics device has no compute shaders)"
                        : s_.scaling == host::Scaling::integer ? "(not at whole multiples)"
                                                               : "(where the picture is shown larger than it's drawn)");
    if (s_.fsr) {
        int sharp = int(s_.sharpness);
        if (ui::SliderInt("FSR sharpness", &sharp, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.sharpness = unsigned(sharp);
    }
    int look = int(s_.look);
    ui::RadioButton("Plain", &look, int(host::Look::plain));
    ImGui::SameLine();
    ui::RadioButton("CRT television", &look, int(host::Look::crt));
    s_.look = host::Look(look);
    if (s_.look == host::Look::crt) {
        int scan = int(s_.scanlines), mask = int(s_.mask);
        if (ui::SliderInt("Scanlines", &scan, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.scanlines = unsigned(scan);
        if (ui::SliderInt("Phosphor stripes", &mask, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.mask = unsigned(mask);
        ui::TextDisabled("The raster is the console's own lines: it shows best at Whole multiples, or a large window.");
    } else {
        ui::Checkbox("Smooth (bilinear; off: sharp pixels)", &s_.smooth);
    }
    if (picture_has_colours() && ui::TreeNode("Colours")) {
        const auto percent = [](const char* name, unsigned& value, int least, int most) {
            int v = int(value);
            if (ui::SliderInt(name, &v, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v);
        };
        percent("Brightness", s_.brightness, 50, 150);
        percent("Contrast", s_.contrast, 50, 150);
        percent("Gamma (higher: lighter shadows)", s_.gamma, 50, 200);
        percent("Saturation", s_.saturation, 0, 200);
        static constexpr const char* kAids[] = {"Off", "Weak red (protan)", "Weak green (deutan)", "Weak blue (tritan)"};
        int aid = int(std::min(s_.colour_aid, 3u));
        if (ui::Combo("Colour blindness aid", &aid, kAids, 4)) s_.colour_aid = unsigned(aid);
        if (s_.colour_aid) percent("The aid's strength", s_.colour_aid_strength, 0, 100);
        if (ui::Button("The game's own colours")) {
            s_.brightness = s_.contrast = s_.gamma = s_.saturation = s_.colour_aid_strength = 100;
            s_.colour_aid = 0;
        }
        ui::TextDisabled("The aid moves what an eye misses of a colour into those it tells apart: shells, items and maps are easier to tell. Seen best with Look at the picture.");
        ImGui::TreePop();
    }
    // (Full screen's mode depends on vsync too: without it, the desktop's own.)
    [[maybe_unused]] const bool was_vsync = s_.vsync;
    ui::Checkbox("Vsync (off: the lowest latency, may tear)", &s_.vsync);
    {
        static constexpr const char* kRates[] = {"60 (original)", "The display's refresh rate", "Unlimited", "A number of my own"};
        static constexpr const char* kRatesAt50[] = {"50 (original)", "The display's refresh rate", "Unlimited", "A number of my own"};
        const bool can = enhance::frame_rate_supported();
        int rate = int(s_.frame_rate);
        ImGui::BeginDisabled(!can);
        if (ui::Combo("Frame rate", &rate, vi_field_hz() < 55 ? kRatesAt50 : kRates, 4)) s_.frame_rate = FrameRate(rate);
        if (s_.frame_rate == FrameRate::custom) {
            int hz = int(std::clamp(s_.frame_rate_hz, kFrameRateLeast, kFrameRateMost));
            if (ui::SliderInt("Pictures a second", &hz, int(kFrameRateLeast), int(kFrameRateMost), "%d", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic))
                s_.frame_rate_hz = unsigned(hz);
            // Left at 60, it's the file's "60" (each frame as it comes), as it would read back at the next start.
            if (ImGui::IsItemDeactivatedAfterEdit() && s_.frame_rate_hz == 60) s_.frame_rate = FrameRate::original;
        }
        ImGui::EndDisabled();
        // The game computes 59.94 frames a second whatever is chosen; more are pictures drawn between them.
        ui::TextDisabled(!can ? kNeedsFrameRate
                                  : s_.frame_rate == FrameRate::display
                                      ? "(pictures drawn between the game's own, one for each refresh of a faster display)"
                                  : s_.frame_rate == FrameRate::unlimited
                                      ? "(pictures between the game's own as fast as they draw, without vsync)"
                                  : s_.frame_rate == FrameRate::custom
                                      ? "(Ctrl+click to type a number; with vsync, no more than the display's refresh)"
                                      : "(each of the game's frames as it comes, as on the console)");
        if (between_off_)
            ui::TextDisabled(low_end_ ? "Off for a low-end GPU (Display, Low-end GPU) until the GPU's times show room."
                                      : "Off for now: this device couldn't keep up with the game itself. Choose a rate again to retry.");
    }
    ImGui::BeginDisabled(!display_.gpu().present_wait);
    ui::Checkbox("Low latency (with vsync: at most one frame waiting)", &s_.low_latency);
    ImGui::EndDisabled();
    if (!display_.gpu().present_wait) {
        ImGui::SameLine();
        ui::TextDisabled("(this graphics device can't wait for a frame to reach the screen)");
    }
    ui::Checkbox("Frame times (F3)", &s_.performance_overlay);
    if (s_.performance_overlay) {
        ImGui::SameLine();
        ui::Checkbox("Only the frame rate", &s_.overlay_short);
    }
    {
        // (A list, not a slider: one that grows while it's dragged runs from under the mouse.)
        char size[16];
        std::snprintf(size, sizeof size, "%u%%", s_.menu_scale);
        if (ui::BeginCombo("This menu's size", size)) {
            for (unsigned k = kMenuScaleLeast; k <= kMenuScaleMost; k += 25) {
                std::snprintf(size, sizeof size, "%u%%", k);
                if (ui::Selectable(size, s_.menu_scale == k)) s_.menu_scale = k;
            }
            ImGui::EndCombo();
        }
    }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // mobile: the display's own refresh, no modes to choose
    ui::SeparatorText("Refresh rate");
    const bool was_match = s_.match_refresh, was_vrr = s_.variable_refresh;
    ui::Checkbox(vi_field_hz() < 55 ? "Fullscreen at a multiple of the game's 50 Hz (100 Hz on a 144 Hz monitor)"
                                    : "Fullscreen at a multiple of 60 Hz (120 Hz on a 144 Hz monitor)", &s_.match_refresh);
    ui::Checkbox("Variable refresh (G-Sync, FreeSync: on in the driver too)", &s_.variable_refresh);
    if ((was_match != s_.match_refresh || was_vrr != s_.variable_refresh || was_vsync != s_.vsync) && display_.fullscreen()) {
        display_.set_picture(picture_of(s_));
        display_.set_fullscreen(true);  // the mode for the new choice
    }
    if (!display_.mode_note().empty()) ui::TextWrapped("%s", display_.mode_note().c_str());
#endif
    if (ui::Button("Look at the picture")) peek_ = true;
    ImGui::SameLine();
    ui::TextDisabled("(any key or button comes back)");

    ui::SeparatorText("Enhancements");
    const float limit = display_.gpu().max_anisotropy;
    ImGui::BeginDisabled(limit <= 1.0f);
    static constexpr unsigned kAniso[] = {1, 2, 4, 8, 16};
    std::snprintf(text, sizeof text, s_.anisotropy <= 1 ? tr("Off (the console's)") : "%ux", s_.anisotropy);
    if (ui::BeginCombo("Anisotropic filtering", text)) {
        for (unsigned a : kAniso) {
            if (float(a) > limit && a > 1) continue;
            std::snprintf(text, sizeof text, a == 1 ? tr("Off (the console's)") : "%ux", a);
            if (ui::Selectable(text, s_.anisotropy == a)) s_.anisotropy = a;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (limit <= 1.0f) ui::TextDisabled("Anisotropic filtering: this GPU doesn't have it.");
    {  // multisampling: the counts the device's colour and depth attachments both have (the renderer keeps to its formats')
        const VkPhysicalDeviceLimits& l = display_.gpu().properties.limits;
        const VkSampleCountFlags counts = l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts;
        std::snprintf(text, sizeof text, s_.msaa <= 1 ? tr("Off (the console's)") : "%ux", s_.msaa);
        if (ui::BeginCombo("Anti-aliasing (MSAA)", text)) {
            for (unsigned n : {1u, 2u, 4u, 8u}) {
                if (n > 1 && !(counts & n)) continue;
                std::snprintf(text, sizeof text, n == 1 ? tr("Off (the console's)") : "%ux", n);
                if (ui::Selectable(text, s_.msaa == n)) s_.msaa = n;
            }
            ImGui::EndCombo();
        }
        if (s_.msaa > 1 && !(counts & s_.msaa)) ui::TextDisabled("This GPU hasn't %ux: the most below it is used.", s_.msaa);
        else ui::TextDisabled("Smooths polygons' and cut-outs' (leaves, grass) edges; costs GPU time and memory, more at a high resolution.");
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
        if (ui::BeginCombo("AMD FSR 3", kFsr3[unsigned(s_.fsr3)])) {
            for (unsigned m = 0; m < 5; ++m) {
                const unsigned need = fsr3_min_scale(Fsr3(m));
                ImGui::BeginDisabled(scale_now < need);
                if (ui::Selectable(kFsr3[m], unsigned(s_.fsr3) == m)) s_.fsr3 = Fsr3(m);
                ImGui::EndDisabled();
                if (scale_now < need) {
                    ImGui::SameLine();
                    ui::TextDisabled("(raise internal resolution to %ux for FSR 3)", need);
                }
            }
            ImGui::EndCombo();
        }
        const unsigned need = fsr3_min_scale(s_.fsr3);
        if (s_.fsr3 == Fsr3::off)
            ui::TextDisabled("Temporal anti-aliasing and upscaling of the 3D scene, before the effects and the HUD.");
        else if (scale_now < need)
            ui::TextDisabled("Raise internal resolution to %ux for FSR 3: until then MSAA is used.", need);
        else if (s_.frame_rate != FrameRate::original && enhance::frame_rate_supported())
            ui::TextDisabled("FSR 3 works at the game's own frame rate (60): with pictures between frames, MSAA is used.");
        else
            ui::TextDisabled("Temporal anti-aliasing of the 3D scene, before the effects and the HUD, in MSAA's place.");
        if (s_.fsr3 != Fsr3::off) {
            ui::Checkbox("FSR 3 frame generation", &s_.fsr3_frame_generation);
            ImGui::SameLine();
            ui::TextDisabled("(a frame made between each two; a display of 120 Hz or more)");
        }
    }
    char distance_label[48];
    std::snprintf(distance_label, sizeof distance_label, s_.draw_distance == 1 ? tr("Original (1x)") : "%ux", s_.draw_distance);
    if (ui::BeginCombo("Draw distance", distance_label)) {
        for (const unsigned distance : {1u, 2u, 4u, 8u, 16u}) {
            std::snprintf(distance_label, sizeof distance_label, distance == 1 ? tr("Original (1x)") : "%ux", distance);
            if (ui::Selectable(distance_label, s_.draw_distance == distance)) s_.draw_distance = distance;
        }
        ImGui::EndCombo();
    }
    float lod = float(s_.lod_bias) / 4.0f;
    if (ui::SliderFloat("Texture LOD bias", &lod, -2.0f, 2.0f, s_.lod_bias == 0 ? "0 (the game's)" : "%+.2f", ImGuiSliderFlags_AlwaysClamp))
        s_.lod_bias = int(std::lround(lod * 4.0f));
    ui::TextDisabled("Below 0: sharper textures in the distance (they may shimmer); above, blurrier.");

    ui::SeparatorText("Graphics device");
    const std::string chosen = s_.gpu.empty() ? "The best one" : s_.gpu;
    if (ui::BeginCombo("Device", chosen.c_str())) {
        if (ui::Selectable("The best one", s_.gpu.empty())) s_.gpu.clear();
        for (const std::string& name : display_.gpu().usable)
            if (ui::Selectable(name.c_str(), name == s_.gpu)) s_.gpu = name;
        ImGui::EndCombo();
    }
    ui::TextDisabled("In use: %s. A change takes effect the next time the game starts.", display_.device_name().c_str());
    if (const std::string& why = display_.gpu().not_preferred; !why.empty())
        ui::TextWrapped("The one chosen isn't in use: %s.", reason(why).c_str());

    ui::SeparatorText("Texture packs");
    ui::Checkbox("Load texture packs", &s_.texture_load);
    ImGui::SameLine();
    ImGui::BeginDisabled(!s_.texture_load);
    if (ui::Button("Reload texture pack")) reload_textures_ = true;
    ImGui::EndDisabled();
    ui::TextDisabled("PNG files in textures/load in the data folder (or folders in it), drawn in place of the textures they are named after; packs with Dolphin's names (tex1_...) work too.");
    const gx::PackStats pack = gx::texture_pack_stats();
    if (s_.texture_load && pack.read) {
        if (pack.files) ui::TextWrapped("The pack has %u textures; %u were drawn from it so far.", unsigned(pack.files), unsigned(pack.replaced));
        else ui::TextWrapped("No texture of a pack was found in textures/load.");
        if (pack.others) ui::TextWrapped("%u other files there are left out: only PNG files named after a texture are read (no .dds).", unsigned(pack.others));
        if (pack.unread) ui::TextWrapped("%u textures of the pack can't be read: the log names them.", unsigned(pack.unread));
    }
    ui::Checkbox("Dump textures", &s_.texture_dump);
    if (s_.texture_dump && pack.not_dumped) ui::TextWrapped("Textures can't be saved to textures/dump: the log says why.");
    ui::TextDisabled("Each texture the game draws saved once to textures/dump, named <hash>_<format>_<width>x<height>.png.");
    ui::TextDisabled("Both take effect when the menu closes (loading switched on reads the folder again; Reload reads it again for "
                     "files added, edited or removed while the game runs).");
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
    if (std::exchange(show_cards_, false)) ImGui::SetScrollHereY(0.0f);
    ui::SeparatorText("Memory cards");
    if (!cards_loaded_) cards_section_defaults();
    const auto changed = [&] { cards_loaded_ = false, history_loaded_ = false; };
    const bool busy = !game_parked() || card_busy();  // (LAN play: the game goes on under the menu)
    if (busy) ui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f),
                                 s_.lan ? "Not while LAN play is on: the game goes on under this menu, and may use the memory card."
                                        : "The game is using the memory card: close the menu a moment to let it finish, then come back.");
    ImGui::BeginDisabled(busy);
    for (uint32_t slot = 0; slot < 2; ++slot) {
        ImGui::PushID(int(slot));
        const char letter = char('A' + slot);
        if (!card_present(slot)) {
            ImGui::AlignTextToFramePadding();
            ui::Text(slot == 0 ? "Card %c: not in (its folder is missing)." : "Card %c: not in.", letter);
            if (slot == 1) ImGui::SameLine();
            if (slot == 1 && ui::SmallButton("Put card B in")) {
                std::string error;
                card_note_ = set_card_inserted(slot, true, error) ? tr("Card B is in (the game sees it the next time it looks at the slot).") : filled("Card B: {0}", error);
                changed();
            }
            ImGui::PopID();
            continue;
        }
        const auto& saves = card_saves_[slot];
        uint32_t used = 0;
        unsigned count = 0;
        for (const CardSave& entry : saves) {
            if (entry.copy == CardSave::Copy::left_out) continue;
            used += entry.blocks;
            ++count;
        }
        const unsigned room = used < kCardBlocks ? kCardBlocks - used : 0u;
        const bool open = count == 1 ? ui::TreeNode("card", "Card %c: 1 save, %u of 251 blocks free", letter, room)
                                     : ui::TreeNode("card", "Card %c: %u saves, %u of 251 blocks free", letter, count, room);
        if (slot == 1) {
            ImGui::SameLine();
            if (ui::SmallButton("Take card B out")) {
                std::string error;
                card_note_ = set_card_inserted(slot, false, error)
                                 ? filled("Card B is out: its folder is now {0}.removed, kept as it is until it goes back in.", qilin::utf8_path(card_folder(slot)))
                                 : filled("Card B: {0}", error);
                changed();
            }
        }
        if (open) {
            ui::TextDisabled("%s", qilin::utf8_path(card_folder(slot)).c_str());
            if (saves.empty()) ui::TextDisabled("No saves.");
            if (!saves.empty() && ImGui::BeginTable("saves", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                // The numbers, the time and the buttons as wide as they are, the names sharing the rest: as
                // shares of the width, a narrow window cut the Delete button off (out of reach), the
                // header "Blocks" and the time saved.
                const ImGuiStyle& st = ImGui::GetStyle();
                const float pad = 2 * st.CellPadding.x;
                ui::TableSetupColumn("Save", ImGuiTableColumnFlags_WidthStretch, 0.6f);
                ui::TableSetupColumn("Blocks", ImGuiTableColumnFlags_WidthFixed, ui::CalcTextSize("Blocks").x + pad);
                ui::TableSetupColumn("Last saved", ImGuiTableColumnFlags_WidthFixed, ui::CalcTextSize("2004-01-01 12:00").x + pad);
                ui::TableSetupColumn("Game", ImGuiTableColumnFlags_WidthStretch, 0.4f);
                ui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed,
                                        ui::CalcTextSize("Export").x + ui::CalcTextSize("Delete").x + 4 * st.FramePadding.x + st.ItemSpacing.x + pad);
                ImGui::TableHeadersRow();
                for (size_t i = 0; i < saves.size(); ++i) {
                    const CardSave& entry = saves[i];
                    ImGui::PushID(int(i));
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(entry.name.empty() ? tr("(no name)") : entry.name.c_str());
                    if (!entry.comment.empty()) ui::TextDisabled("%s", entry.comment.c_str());
                    if (entry.copy != CardSave::Copy::only) {  // (several files of one save: which is which)
                        ui::TextWrapped("%s", qilin::utf8_path(entry.file.filename()).c_str());
                        ui::TextWrapped(entry.copy == CardSave::Copy::used ? "The copy the game uses" : "Another copy of the save, not used");
                    }
                    ImGui::TableNextColumn();
                    ui::Text("%u", entry.blocks);
                    ImGui::TableNextColumn();
                    ui::TextUnformatted(card_time_text(entry.time).c_str());
                    ImGui::TableNextColumn();
                    if (entry.this_game) ui::TextUnformatted("This game");
                    else ui::TextDisabled("%s", entry.game.c_str());
                    ImGui::TableNextColumn();
                    if (ui::SmallButton("Export")) {
                        std::filesystem::path written;
                        std::string error;
                        card_note_ = card_export(entry.file, typed_path(export_folder_), written, error) ? filled("Exported to {0}.", qilin::utf8_path(written))
                                                                                                         : filled("Not exported: {0}", reason(error));
                    }
                    ImGui::SameLine();
                    if (ui::SmallButton("Delete")) ui::OpenPopup("Delete this save?");
                    if (ui::BeginPopupModal("Delete this save?", nullptr,
                                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
                        // (Wrapped within the screen: the window sizes itself to its text, which ran past a narrow one's edge.)
                        ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 32.0f, ImGui::GetIO().DisplaySize.x * 0.85f));
                        ui::Text("Delete %s (%s) from card %c?", entry.name.c_str(), entry.this_game ? tr("This game") : entry.game.c_str(), letter);
                        ui::TextUnformatted("A copy is kept in the previous saves (Save recovery, below), to restore it from.");
                        if (entry.copy == CardSave::Copy::used)
                            ui::TextUnformatted("The game then uses the other copy of this save on the card.");
                        ImGui::PopTextWrapPos();
                        // (A controller's back button keeps it too, as in the quit question: only the keyboard's Esc did.)
                        if (ui::Button("Keep it") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                            ImGui::IsKeyPressed(ImGui::GetIO().ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight, false))
                            ImGui::CloseCurrentPopup();
                        ImGui::SetItemDefaultFocus();
                        ImGui::SameLine();
                        if (ui::Button("Delete")) {
                            std::string error;
                            if (card_delete(slot, entry.file, error)) {
                                card_note_ = filled("Deleted {0} from card {1}.", entry.name, std::string_view(&letter, 1));
                                if (entry.this_game) card_restart_offered_ = true;
                            } else {
                                card_note_ = filled("Not deleted: {0}", reason(error));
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
            for (const std::string& problem : card_problems_[slot]) ui::TextDisabled("Not read: %s", problem.c_str());
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ui::InputText("Export to (a folder)", export_folder_, sizeof export_folder_);
    ui::InputText("Import from (a .gci, .gcs or .sav file)", import_path_, sizeof import_path_);
    ui::Checkbox("Replace this game's save of the same name (kept in the previous saves first)", &import_replace_);
    for (uint32_t slot = 0; slot < 2; ++slot) {
        if (!card_present(slot)) continue;
        if (slot) ImGui::SameLine();
        char text[64];
        std::snprintf(text, sizeof text, tr("Import onto card %c"), char('A' + slot));
        ImGui::BeginDisabled(!import_path_[0]);
        if (ui::Button(text)) {
            std::string said, error;
            if (card_import(slot, typed_path(import_path_), import_replace_, said, error)) {
                card_note_ = said;
                card_restart_offered_ = true;
            } else {
                card_note_ = filled("Not imported: {0}", reason(error));
            }
            changed();
        }
        ImGui::EndDisabled();
    }
    ImGui::EndDisabled();
    if (!card_note_.empty()) ui::TextWrapped("%s", card_note_.c_str());
    if (card_restart_offered_) {
        // (The game reads its save at its start; until then it plays on with the one it read, and its
        // next save writes that over the change made here: the one written over is in the history.)
        ui::TextWrapped("The game reads its save when it starts: restart it to play the changed save, before the game saves again.");
        if (ui::Button("Restart the game")) {
            (void)save_and_restart(card_note_);
        }
    }
    ui::TextDisabled("Each save is a .gci file in its card's folder, as emulators and card managers keep them. A .gcs or .sav "
                        "put in the folder is made a .gci the next time the game looks at the card (the original kept).");
}

// The settings first, so the restart keeps them; as for a restore.
bool Menu::save_and_restart(std::string& note) {
    std::string why;
    if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
    if (s_.save_allowed && !save_settings_after_others(folder_, s_, &why)) {
        note = filled("Settings could not be saved ({0}): not restarted.", reason(why));
        return false;
    }
    restart_game();
    return true;
}

// Asked first, as for a save's deletion: one press in the list ended the race and put an older save back.
void Menu::restore_question() {
    if (restore_file_.empty()) return;
    if (!ui::IsPopupOpen("Restore this save?")) ui::OpenPopup("Restore this save?");
    if (!ui::BeginPopupModal("Restore this save?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) return;
    ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 32.0f, ImGui::GetIO().DisplaySize.x * 0.85f));
    ui::Text("%s", restore_label_.c_str());
    ui::TextUnformatted("The save in use now is kept in the previous saves first. The race you are in ends, and the game restarts.");
    ImGui::PopTextWrapPos();
    if (ui::Button("Leave it as it is") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
        ImGui::IsKeyPressed(ImGui::GetIO().ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight, false)) {
        restore_file_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SetItemDefaultFocus();
    const ImGuiStyle& st = ImGui::GetStyle();  // (side by side where the screen has room for both)
    if (ui::CalcTextSize("Leave it as it is").x + ui::CalcTextSize("Restore and restart").x + 4 * st.FramePadding.x + st.ItemSpacing.x < ImGui::GetIO().DisplaySize.x * 0.85f)
        ImGui::SameLine();
    if (ui::Button("Restore and restart")) {
        if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
        // The settings are saved first so the restart keeps them; with saving off this run (mkdd.ini
        // couldn't be read, and is kept as it was) there is nothing to keep, and the restore, which
        // doesn't need them, goes ahead.
        std::string why;
        if (s_.save_allowed && !save_settings_after_others(folder_, s_, &why))
            restore_note_ = filled("Settings could not be saved ({0}); restore was not queued.", reason(why));
        else if (request_save_restore(folder_, restore_file_, restore_note_)) {
            restore_pending_ = true;
            restart_game();
        }
        restore_file_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void Menu::game_page() {
    ui::SeparatorText("Sound and language");
    int volume = int(s_.volume);
    if (ui::SliderInt("Volume", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.volume = unsigned(volume), s_.muted = false;
    const auto percent = [](const char* name, unsigned& value) {
        int v = int(value);
        if (ui::SliderInt(name, &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v);
    };
    percent("Music", s_.music_volume);
    percent("Effects and engines", s_.effects_volume);
    percent("The drivers' voices", s_.voices_volume);
    ui::Checkbox("Sound off", &s_.muted);
    ui::Checkbox("The same sound on both sides (mono)", &s_.mono);
    ui::SliderInt("Balance (left, right)", &s_.balance, -100, 100, "%d", ImGuiSliderFlags_AlwaysClamp);
    ui::Checkbox("Night mode", &s_.night);
    ui::TextDisabled("Loud moments quieter and quiet ones louder, to play at a low volume.");
    ui::Checkbox("Mute when unfocused", &s_.mute_unfocused);
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    ui::Checkbox("Pause when another window has the focus", &s_.pause_unfocused);
    ui::Checkbox("Pause when the computer sleeps", &s_.pause_asleep);
#elif defined(QILIN_ANDROID)  // (iPadOS holds an app out of the front by itself)
    ui::Checkbox("Pause when another app is in front", &s_.pause_unfocused);  // (split screen, the notifications, a call's screen)
#endif
    ui::Checkbox("Pause when a playing controller is disconnected", &s_.pause_on_disconnect);
    if (s_.lan) ui::TextDisabled("(none of these pauses while LAN play is on: the other players go on)");
    static constexpr const char* kOutputs[] = {"Stereo", "Surround (5.1 from the game's Dolby Surround)", "The device's own (surround where it has six speakers)"};
    int output = int(s_.sound_output);
    if (ui::Combo("Sound output", &output, kOutputs, 3)) s_.sound_output = host::SoundOutput(output);
    if (s_.sound_output != host::SoundOutput::stereo)
        ui::TextDisabled("For surround, choose Surround in the game's own sound options too.");
    // The playback device: the system's default (followed when it changes: a
    // controller with a headset socket, a streaming app or a monitor can take
    // the default over while the game runs), or one by name.
    // (Listed anew each time the list is opened: a headset connected since the page was first seen was missing until a restart.)
    if (ui::BeginCombo("Sound device", s_.sound_device.empty() ? "The system's default" : s_.sound_device.c_str())) {
        if (ImGui::IsWindowAppearing()) sound_devices_ = host::AudioOut::playback_devices();
        if (ui::Selectable("The system's default", s_.sound_device.empty())) s_.sound_device.clear();
        for (size_t i = 0; i < sound_devices_.size(); ++i) {
            const std::string& name = sound_devices_[i];
            ImGui::PushID(int(i));
            if (ImGui::Selectable(name.c_str(), s_.sound_device == name)) s_.sound_device = name;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (sound_from_ == SoundFrom::none) ui::TextWrapped("No sound device is playing: the game is silent until one is connected.");
    else if (sound_from_ == SoundFrom::standing_in && !s_.sound_device.empty())
        ui::TextWrapped("%s", filled("{0} isn't there or won't open: the system's default plays instead.", s_.sound_device).c_str());
    int latency = int(s_.sound_latency_ms);
    if (ui::SliderInt("Sound latency", &latency, int(host::AudioOut::kLeastLatencyMs), int(host::AudioOut::kMostLatencyMs),
                         "%d ms", ImGuiSliderFlags_AlwaysClamp))
        s_.sound_latency_ms = unsigned(latency);
    ui::TextDisabled("Sound queued ahead of the device: less is closer to the picture; too little for the PC, gaps (the log says).");
    // The disc's own languages (the build's description: the USA disc has English only, the European
    // one five); a saved one it hasn't is read as English (os.cpp's set_console).
    static constexpr const char* kLanguages[] = {"English", "German", "French", "Spanish", "Italian"};
    const qilin::Build* disc = qilin::running_build();
    const unsigned shown = s_.language < 5 && (!disc || disc->offers_language(s_.language)) ? s_.language : 0;
    if (ui::BeginCombo("Language (from the next start)", kLanguages[shown])) {
        for (unsigned code = 0; code < 5; ++code)
            if (disc ? disc->offers_language(code) : code == 0)
                if (ui::Selectable(kLanguages[code], shown == code)) s_.language = code;
        ImGui::EndCombo();
    }

    // The menu's own language, at once.
    const auto language_name = [](const std::string& code) {
        for (size_t i = 0; i < std::size(kMenuLanguages); ++i)
            if (code == kMenuLanguages[i]) return kMenuLanguageNames[i];
        return "The system's language";
    };
    if (ui::BeginCombo("This menu's language", language_name(s_.menu_language))) {
        if (ui::Selectable("The system's language", s_.menu_language == "auto")) s_.menu_language = "auto", speak_settings();
        for (size_t i = 0; i < std::size(kMenuLanguages); ++i)
            if (ImGui::Selectable(kMenuLanguageNames[i], s_.menu_language == kMenuLanguages[i])) s_.menu_language = kMenuLanguages[i], speak_settings();
        ImGui::EndCombo();
    }

    ui::SeparatorText("The GameCube's own settings (read the next time the game starts)");
    static constexpr const char* kSound[] = {"Mono", "Stereo"};
    int sound = std::clamp(int(s_.sound), 0, 1);
    if (ui::Combo("Sound", &sound, kSound, 2)) s_.sound = unsigned(sound);
    if (disc && disc->video == qilin::Video::Pal) {  // a PAL console: 50 or 60 Hz, no progressive scan
        ui::Checkbox("60 Hz (EuRGB60; off: 50 Hz)", &s_.eu_rgb60);
        ui::TextDisabled("The game asks at every start and offers this as its answer. What is chosen there is saved here.");
    } else {
        ui::Checkbox("Progressive scan (480p; off: interlaced)", &s_.progressive);
        ui::TextDisabled("The game saves its own choice here when it asks at start-up.");
        ui::Checkbox("Component cable plugged in", &s_.component_cable);
        ui::TextDisabled(s_.component_cable ? "While it is saved on, the game starts in progressive scan without asking; hold B at start-up to be asked."
                                               : "Without one the game never offers progressive scan and stays interlaced.");
    }

    ui::Checkbox("Skip the opening film", &s_.skip_opening);
    ui::TextDisabled("Straight on to the title screen, as if Start were pressed.");

    ui::SeparatorText("Lap times");
    ui::Checkbox("Say each lap's time", &s_.lap_times);
    ui::TextDisabled("With how far it is from your best on that course and in that class. With one player.");
    if (ui::TreeNode("Your best times")) {
        if (!times_loaded_) times_ = laps::load_book(folder_).rows(), times_loaded_ = true;
        if (times_.empty()) ui::TextWrapped("None yet: each race you drive to its end is kept, in race-times.csv in the data folder.");
        else if (ImGui::BeginTable("times", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            const auto cell = [](const std::string& text) { ImGui::TableNextColumn(), ImGui::TextWrapped("%s", text.c_str()); };
            ImGui::TableNextRow();
            cell(tr("Course")), cell(tr("Class")), cell(tr("Best lap")), cell(tr("Best race")), cell(tr("Races"));
            for (const laps::Book::Row& r : times_) {
                ImGui::TableNextRow();
                cell(laps::course_name(r.course)), cell(laps::level_name(r.level)), cell(laps::time_text(r.lap)), cell(laps::time_text(r.race)), cell(std::to_string(r.races));
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    } else times_loaded_ = false;

    ui::SeparatorText("Mods");
    ui::Checkbox("Use the files in the mods folder", &s_.mods);
    ui::TextWrapped("A changed course, music or other file of the game goes into the folder mods in the data folder, named as on the disc: mods/Course/Luigi.arc, or with a folder for each mod. From the next start.");
    if (g_own_files_used || g_own_files_left_out)
        ui::TextWrapped("In use now: %d files. Left out, as the disc has none of that name: %d.", int(g_own_files_used), int(g_own_files_left_out));

    ui::SeparatorText("Disc drive");
    {
        // The cover, as the console's: the game stops and says so while it's open; the disc image
        // may be changed meanwhile (dvd.cpp reads it again when the cover closes).
        const bool open = g_disc_cover_open.load(std::memory_order_relaxed);
        if (ui::Button(open ? "Close the disc cover" : "Open the disc cover")) g_disc_cover_open.store(!open, std::memory_order_relaxed);
        ImGui::SameLine();
        ui::TextDisabled(open ? "Open: the game waits for it to close." : "Closed.");
        // (os.hpp's g_disc_speed, read as each read starts: at once)
        static constexpr const char* kSpeeds[] = {"The console's own", "2x", "4x", "8x", "As fast as this device reads"};
        static constexpr unsigned kSpeed[] = {1, 2, 4, 8, 0};
        int at = 0;
        for (int i = 0; i < 5; ++i)
            if (s_.disc_speed == kSpeed[i]) at = i;
        if (ui::Combo("Disc speed", &at, kSpeeds, 5)) s_.disc_speed = kSpeed[at];
        ui::TextDisabled("Faster than the console's: shorter loading. How the game plays stays the same.");
    }

    ui::SeparatorText("LAN play (from the next start)");
    ui::Checkbox("Broadband Adapter fitted", &s_.lan);
    ui::TextDisabled("The game then offers LAN play: each console is a copy of the game, on this computer or another on the network.");
    ImGui::BeginDisabled(!s_.lan);
    int port = int(s_.lan_port);
    if (ui::InputInt("UDP port", &port, 1, 100)) s_.lan_port = unsigned(std::clamp(port, 1024, 65535));
    ui::Checkbox("Find the copies on this network (multicast)", &s_.lan_multicast);
    {
        char peers[256] = {};
        std::snprintf(peers, sizeof peers, "%s", s_.lan_peers.c_str());
        if (ui::InputText("Other computers", peers, sizeof peers)) {
            std::vector<std::string> parsed;
            std::string why;
            lan_note_ = lan::parse_peers(peers, parsed, why) ? std::string() : why;
            if (lan_note_.empty()) s_.lan_peers = peers;
        }
        ui::TextDisabled("Names or addresses, comma separated, each with :port if it uses another (for a VPN or another network).");
        if (!lan_note_.empty()) ui::TextWrapped("Not kept: %s", reason(lan_note_).c_str());
    }
    ImGui::EndDisabled();
    ui::TextWrapped("Now: %s", reason(lan_status()).c_str());
    if (s_.lan) {
        const auto listed = [](const std::vector<std::string>& all) {
            std::string out;
            for (const std::string& one : all) out += (out.empty() ? "" : ", ") + one;
            return out;
        };
        const std::vector<LanConsole> consoles = lan_consoles();
        std::vector<std::string> heard;
        for (const LanConsole& one : consoles) heard.push_back(one.address);
        if (heard.empty()) ui::TextWrapped("No other console heard so far: on each one, start LAN play in the game.");
        else ui::TextWrapped("Consoles heard: %d (%s)", int(heard.size()), listed(heard).c_str());
        for (const LanConsole& one : consoles)
            if (one.match != LanMatch::same) ImGui::TextWrapped("%s", filled(lan_mismatch_text(one.match), one.address).c_str());
        if (const uint64_t now = SDL_GetTicks(); own_addresses_at_ == 0 || now - own_addresses_at_ > 5000)
            own_addresses_ = listed(lan::own_addresses()), own_addresses_at_ = std::max<uint64_t>(now, 1);
        if (!own_addresses_.empty()) ui::TextWrapped("This computer's address, for the others' \"Other computers\": %s", own_addresses_.c_str());
    }
    // (Not where this run's settings aren't kept: the new start would have the old ones.)
    if (s_.save_allowed && waits_for_start(s_, started_)) {
        ImGui::PushID("waits for a start");
        ui::TextWrapped("What you have chosen here is used from the next start. Restarting now ends the race you are in.");
        if (ui::Button("Restart the game")) (void)save_and_restart(start_note_);
        if (!start_note_.empty()) ui::TextWrapped("%s", start_note_.c_str());
        ImGui::PopID();
    }

    cards_section();

    ui::SeparatorText("Save recovery");
    ui::TextWrapped("The five latest previous copies of each save are kept. Restore restarts the game; the current save is backed up first.");
#if defined(QILIN_ANDROID)
    // (An app can't start its process again: restart_program ends it, and the launcher opens the game again.)
    ui::TextWrapped("On Android the game closes for a moment to restore, and opens again with the save restored.");
#endif
    if (ui::TreeNode("Previous saves")) {
        if (!history_loaded_ || ui::Button("Refresh previous saves")) { save_history_ = save_backups(folder_); history_loaded_ = true; }
        const auto& backups = save_history_;
        if (backups.empty()) ui::TextDisabled("No previous saves yet.");
        for (size_t i = 0; i < backups.size(); ++i) {
            ImGui::PushID(int(i));
            ui::TextWrapped("%s", backups[i].label.c_str());
            if (ui::Button("Restore and restart")) restore_file_ = backups[i].file, restore_label_ = backups[i].label;
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    if (restore_pending_) {
        ui::TextUnformatted("A save restore is queued for the next start.");
        if (ui::Button("Cancel queued restore") && cancel_save_restore(folder_, restore_note_))
            restore_pending_ = false;
    }
    if (!restore_note_.empty()) ui::TextWrapped("%s", reason(restore_note_).c_str());
    restore_question();

    ui::SeparatorText("Pictures and reports");
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    if (ui::Button("Open the data folder")) {
        const std::string url = host::file_url(folder_);
        if (!SDL_OpenURL(url.c_str())) notify(filled("The folder couldn't be opened: {0}. It is {1}", SDL_GetError(), qilin::utf8_path(folder_)));
    }
    ImGui::SameLine();
#else
    if (ui::Button("Save a screenshot")) take_screenshot();
    ImGui::SameLine();
#endif
    if (ui::Button("Copy details for a report"))
        notify(SDL_SetClipboardText(report_details().c_str()) ? "Copied: paste it into your report." : "The system refused the copy.", kBannerMs);
    ui::SeparatorText("About");
    ui::TextWrapped("Mario Kart: Double Dash!! QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
                       MKDD_VERSION);
    ui::TextWrapped("Graphics: Vulkan. Window, sound and input: SDL3 (zlib). Menu: Dear ImGui (MIT). SMAA (MIT, Jimenez et al.). "
                       "AMD FidelityFX FSR 1 and FSR 3 (MIT).");
    ui::TextWrapped("Settings file: %s", qilin::utf8_path(settings_file(folder_)).c_str());
    ui::TextWrapped("Saves, screenshots, captures and the pipeline cache: %s", qilin::utf8_path(folder_).c_str());
}

}  // namespace mkdd
