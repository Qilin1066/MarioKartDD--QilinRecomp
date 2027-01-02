// The settings menu, its hint, the F3 readout and the touch controls as they look, without a window or a
// graphics device: the menu itself (menu.cpp) over a stand-in display, ImGui's triangles drawn in memory.
//
//   mkdd_menu_view                    every language on many screens: nothing cut off, no control too small
//   mkdd_menu_view <folder> [name]    the same as pictures (PNG), those whose name holds `name` only
//   mkdd_menu_view --bench            what one frame of each costs: time and allocations
#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_vulkan.h>
#include <imgui_internal.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "hotkeys.hpp"
#include "input.hpp"
#include "input_map.hpp"
#include "menu.hpp"
#include "menu_text.hpp"
#include "race_readouts.hpp"
#include "texture.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/file_worker.hpp"
#include "qilin/host/image.hpp"
#include "qilin/host/vulkan.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"

namespace {
std::atomic<uint64_t> g_allocations{0};
bool g_capture_pixels = false;
uint32_t g_pad_revision = 0;
uint32_t g_pad_buttons = qilin::host::kPadA | qilin::host::kPadLB;
void* counted(size_t n) {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
}  // namespace
void* operator new(size_t n) { return counted(n); }
void* operator new[](size_t n) { return counted(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }

// ---- The stand-in display: a window of SDL's dummy driver, and controllers of its own.
namespace qilin::host {
std::vector<std::string> refused_pads() { return {}; }
struct Display::Impl {
    SDL_Window* window = nullptr;
    Gpu gpu;
    FrameTimes times;
    Picture picture;
    std::string note, device = "NVIDIA GeForce RTX 4070 Laptop GPU";
    std::vector<Controller> pads;
};
Display::Display(const Options& o) : impl_(std::make_unique<Impl>()) {
    impl_->window = SDL_CreateWindow("menu", int(o.width), int(o.height), 0);
    impl_->gpu.name = impl_->device;
    impl_->gpu.usable = {impl_->device, "AMD Radeon(TM) 780M Graphics"};
    impl_->gpu.max_anisotropy = 16;
    for (int i = 0; i < 1200; ++i) impl_->times.add(i % 97 ? 16.6 + (i % 5) * 0.1 : 24.0);
    impl_->pads = {{"guid:a:1:0", "DualSense Wireless Controller", 1}, {"guid:b:2:0", "Xbox Wireless Controller", 2},
                   {"guid:c:3:0", "Nintendo Switch Pro Controller", 3}, {"guid:d:4:0", "Logitech G29 Driving Force Racing Wheel", 4}};
}
Display::~Display() { SDL_DestroyWindow(impl_->window); }
uint32_t Display::buttons_for_menu() const { return 0; }
std::vector<Display::Controller> Display::controllers() const { return impl_->pads; }
void Display::set_player_controllers(const std::array<std::string, kPlayerPlaces>&) {}
void Display::reset_player_order() {}
int Display::joined_pads() const { return int(impl_->pads.size()); }
bool Display::pad_connected(int place) const { return size_t(place) < impl_->pads.size(); }
std::string Display::player_controller_name(int place) const { return pad_connected(place) ? impl_->pads[size_t(place)].name : ""; }
PadState Display::pad_state(int place) const {
    PadState p;
    p.connected = pad_connected(place), p.lx = 0.4f, p.ry = -0.7f, p.lt = 0.5f, p.rt = 1.0f;
    if (p.connected) p.id = impl_->pads[size_t(place)].id, p.mapping_revision = g_pad_revision;
    return p;
}
uint32_t Display::pad_buttons_for_menu(int) const { return g_pad_buttons; }
bool Display::focused() const { return true; }
bool Display::cursor_hidden() const { return false; }
void Display::set_input_thresholds(unsigned, unsigned) {}
void Display::try_rumble(unsigned) {}
const FrameTimes& Display::frame_times() const { return impl_->times; }
const std::string& Display::mode_note() const { return impl_->note; }
Gpu& Display::gpu() { return impl_->gpu; }
VkPipelineCache Display::pipeline_cache() const { return VK_NULL_HANDLE; }
std::vector<uint8_t> Display::capture(uint32_t& w, uint32_t& h, uint32_t, bool) {
    if (!g_capture_pixels) return {};
    w = h = 1;
    return {10, 20, 30, 255};
}
bool Display::has_tilt(int place) const { return place == 0; }
const std::string& Display::device_name() const { return impl_->device; }
bool Display::fsr_available() const { return true; }
void Display::set_picture(const Picture& p) { impl_->picture = p; }
bool Display::fullscreen() const { return false; }
bool Display::set_fullscreen(bool) { return true; }
std::vector<std::string> Display::monitors() const { return {"DELL U2720Q", "LG TV SSCR2"}; }
bool Display::move_to(const std::string&) { return true; }
void* Display::sdl_window() const { return impl_->window; }
VkFormat Display::swap_format() const { return VK_FORMAT_B8G8R8A8_UNORM; }
uint32_t Display::swap_image_count() const { return 3; }
void Display::set_event_hook(std::function<bool(const void*)>) {}
void Display::set_overlay(std::function<void(VkCommandBuffer)>) {}
}  // namespace qilin::host

// ---- ImGui's Vulkan side: its textures are taken as made.
bool ImGui_ImplVulkan_LoadFunctions(uint32_t, PFN_vkVoidFunction (*)(const char*, void*), void*) { return true; }
bool ImGui_ImplVulkan_Init(ImGui_ImplVulkan_InitInfo*) {
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    return true;
}
void ImGui_ImplVulkan_Shutdown() {
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) t->SetTexID(ImTextureID_Invalid), t->SetStatus(ImTextureStatus_Destroyed);
    ImGui::GetIO().BackendFlags &= ~(ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset);
}
void ImGui_ImplVulkan_NewFrame() {}
void ImGui_ImplVulkan_RenderDrawData(ImDrawData*, VkCommandBuffer, VkPipeline) {}
void ImGui_ImplVulkan_CreateMainPipeline(const ImGui_ImplVulkan_PipelineInfo*) {}

namespace mkdd {
struct MenuProbe {
    static void open(Menu& m) { m.open_ = true, m.opening_ = false, m.focus_next_ = true; }
    static bool restart_offered(const Menu& m) { return m.s_.save_allowed && waits_for_start(m.s_, m.started_); }
    static void note_start(Menu& m, std::string note) { m.start_note_ = std::move(note); }
    static const char* import_path(const Menu& m) { return m.import_path_; }
    static void ask_restore(Menu& m, const std::filesystem::path& file, std::string label) { m.restore_file_ = file, m.restore_label_ = std::move(label); }
    static bool asks_restore(const Menu& m) { return !m.restore_file_.empty(); }
    static void arrange(Menu& m) { m.arranging_ = true; }
    static void hint(Menu& m, bool on) { m.hint_until_ = on ? SDL_GetTicks() + 100000 : 0, m.built_ms_ = 0; }
    static void again(Menu& m) { m.active_ms_ = SDL_GetTicks(), m.built_ms_ = 0; }
    static void given_up(Menu& m) { m.between_off_ = m.columns_off_ = m.scale_down_ = true; }
    static void turn(Menu& m, int page) { m.turn_to_ = page; }
    static int page(const Menu& m) { return m.page_; }
    static bool quits(const Menu& m) { return m.quit_; }
    static bool closes(const Menu& m) { return m.close_asked_ || !m.open_; }
    static void back(Menu& m) { m.close_now(); }
    static bool opens(const Menu& m) { return m.opening_; }
    static void capture(Menu& m, int control) { m.begin_capture(control); }
    static bool captures(const Menu& m) { return m.capture_ >= 0; }
    static std::string note(const Menu& m) { return m.banner_.note(SDL_GetTicks()); }
    static void quiet(Menu& m) { m.notify("", 0); }
    static bool capturing(const Menu& m) { return m.frames_wanted_ != 0; }
    static void start_binding(Menu& m) { m.begin_capture(kCtlA); }
    static bool binding_ready(Menu& m) { return m.capture_ready(); }
    static bool binding_cancelled(const Menu& m) { return m.capture_ < 0 && note(m) == "Binding cancelled: the controller changed."; }
    static void expire_report(Menu& m) { m.capture_last_frame_ms_ = m.capture_last_picture_ms_ = SDL_GetTicks() - 1000; }
    static void send(Menu& m, const SDL_Event& e) { (void)m.handle(&e); }
    static const TouchLayout& touch(const Menu& m) { return m.touch_; }
};
}  // namespace mkdd

namespace {
int g_wrong = 0;

struct Screen {
    const char* name;
    int w, h;
    float scale;       // the display's (a phone's 3 pixels to a point)
    unsigned zoom;     // the player's own size of the menu
    float inches;      // the diagonal, for a finger's reach
};
constexpr Screen kScreens[] = {
    {"720p", 1280, 720, 1.0f, 100, 0},        {"deck", 1280, 800, 1.0f, 125, 7},       {"vga", 640, 480, 1.0f, 100, 0},
    {"phone", 3200, 1440, 3.5f, 100, 6.8f},   {"smallphone", 1600, 720, 2.0f, 100, 6.5f}, {"ipad", 1080, 810, 1.0f, 100, 10.2f},
    {"ultrawide", 3440, 1440, 1.0f, 100, 0},  {"4k", 3840, 2160, 2.0f, 100, 0},
};

void textures_made() {
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {
        if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) t->SetTexID(ImTextureID(1)), t->SetStatus(ImTextureStatus_OK);
        if (t->Status == ImTextureStatus_WantDestroy) t->SetTexID(ImTextureID_Invalid), t->SetStatus(ImTextureStatus_Destroyed);
    }
}

const ImTextureData* font_texture() {
    for (const ImTextureData* t : ImGui::GetPlatformIO().Textures)
        if (t->Status == ImTextureStatus_OK && t->Pixels) return t;
    return nullptr;
}

std::vector<uint8_t> paint(int w, int h) {
    std::vector<uint8_t> out(size_t(w) * size_t(h) * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t* p = &out[(size_t(y) * size_t(w) + size_t(x)) * 4];
            p[0] = uint8_t(60 + 60 * y / h), p[1] = uint8_t(120 + 60 * x / w), p[2] = 170, p[3] = 255;
        }
    const ImDrawData* data = ImGui::GetDrawData();
    for (const ImDrawList* list : data->CmdLists)
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback) continue;
            const ImTextureData* tex = cmd.TexRef._TexData ? cmd.TexRef._TexData : font_texture();
            const float cx0 = std::max(0.0f, cmd.ClipRect.x), cy0 = std::max(0.0f, cmd.ClipRect.y);
            const float cx1 = std::min(float(w), cmd.ClipRect.z), cy1 = std::min(float(h), cmd.ClipRect.w);
            for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
                const ImDrawVert* v[3];
                for (unsigned k = 0; k < 3; ++k) v[k] = &list->VtxBuffer[int(cmd.VtxOffset + list->IdxBuffer[int(cmd.IdxOffset + i + k)])];
                const float ax = v[0]->pos.x, ay = v[0]->pos.y, bx = v[1]->pos.x - ax, by = v[1]->pos.y - ay, dx = v[2]->pos.x - ax, dy = v[2]->pos.y - ay;
                const float area = bx * dy - by * dx;
                if (std::fabs(area) < 1e-6f) continue;
                const int x0 = int(std::max(cx0, std::floor(std::min({v[0]->pos.x, v[1]->pos.x, v[2]->pos.x})))), x1 = int(std::min(cx1, std::ceil(std::max({v[0]->pos.x, v[1]->pos.x, v[2]->pos.x}))));
                const int y0 = int(std::max(cy0, std::floor(std::min({v[0]->pos.y, v[1]->pos.y, v[2]->pos.y})))), y1 = int(std::min(cy1, std::ceil(std::max({v[0]->pos.y, v[1]->pos.y, v[2]->pos.y}))));
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x) {
                        const float px = float(x) + 0.5f - ax, py = float(y) + 0.5f - ay;
                        const float s = (px * dy - py * dx) / area, t = (bx * py - by * px) / area, r = 1 - s - t;
                        // (A pixel on an edge two triangles share is one's only: the one it lies left or above of, near enough.)
                        if (s < 0 || t < 0 || r < 0 || (r == 0 && area > 0)) continue;
                        float c[4];
                        for (int k = 0; k < 4; ++k)
                            c[k] = (r * float((v[0]->col >> (8 * k)) & 255) + s * float((v[1]->col >> (8 * k)) & 255) + t * float((v[2]->col >> (8 * k)) & 255)) / 255.0f;
                        if (tex) {
                            const float u = (r * v[0]->uv.x + s * v[1]->uv.x + t * v[2]->uv.x) * float(tex->Width) - 0.5f;
                            const float q = (r * v[0]->uv.y + s * v[1]->uv.y + t * v[2]->uv.y) * float(tex->Height) - 0.5f;
                            const int iu = int(std::floor(u)), iq = int(std::floor(q));
                            float a = 0;
                            for (int j = 0; j < 4; ++j) {
                                const int tx = std::clamp(iu + (j & 1), 0, tex->Width - 1), ty = std::clamp(iq + (j >> 1), 0, tex->Height - 1);
                                const uint8_t* texel = tex->Pixels + size_t(tx + ty * tex->Width) * size_t(tex->BytesPerPixel);
                                a += float(texel[tex->BytesPerPixel - 1]) * ((j & 1) ? u - float(iu) : 1 - (u - float(iu))) * ((j >> 1) ? q - float(iq) : 1 - (q - float(iq)));
                            }
                            c[3] *= a / 255.0f;
                        }
                        uint8_t* p = &out[(size_t(y) * size_t(w) + size_t(x)) * 4];
                        for (int k = 0; k < 3; ++k) p[k] = uint8_t(std::lround(float(p[k]) * (1 - c[3]) + 255.0f * c[k] * c[3]));
                    }
            }
        }
    return out;
}

// Letters (the font's quads) whose right or left side lies outside what is shown of their window.
unsigned cut_letters(float& worst) {
    unsigned cut = 0;
    const ImDrawData* data = ImGui::GetDrawData();
    const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
    for (const ImDrawList* list : data->CmdLists)
        for (const ImDrawCmd& cmd : list->CmdBuffer)
            for (unsigned i = 0; i + 5 < cmd.ElemCount; i += 6) {
                const ImDrawIdx* at = &list->IdxBuffer[int(cmd.IdxOffset + i)];
                const ImDrawVert &a = list->VtxBuffer[int(cmd.VtxOffset + at[0])], &c = list->VtxBuffer[int(cmd.VtxOffset + at[2])];
                if (at[3] != at[0] || at[4] != at[2] || a.uv.x == c.uv.x || a.uv.y == c.uv.y || (a.uv.x == white.x && a.uv.y == white.y)) continue;
                if (c.pos.y < cmd.ClipRect.y || a.pos.y > cmd.ClipRect.w) continue;  // (scrolled away)
                const float out = std::max(c.pos.x - cmd.ClipRect.z, cmd.ClipRect.x - a.pos.x);
                if (out > 1.0f) ++cut, worst = std::max(worst, out);
            }
    return cut;
}

struct Bench {
    using Clock = std::chrono::steady_clock;
    static void run(const char* name, mkdd::Menu& menu) {
        constexpr int kFrames = 300;
        for (int i = 0; i < 5; ++i) mkdd::MenuProbe::again(menu), menu.tick(), textures_made();
        const uint64_t before = g_allocations, imgui = uint64_t(ImGui::GetIO().MetricsRenderVertices);
        const auto start = Clock::now();
        for (int i = 0; i < kFrames; ++i) mkdd::MenuProbe::again(menu), menu.tick();
        const double us = std::chrono::duration<double, std::micro>(Clock::now() - start).count() / kFrames;
        std::printf("%-22s %7.1f us  %6.1f allocations  %6llu vertices a frame\n", name, us, double(g_allocations - before) / kFrames, static_cast<unsigned long long>(imgui));
    }
};

// The menu, just opened, and its question answer the first press, the question with its first answer, whatever the
// mouse did before; a key or a controller's button held since the game presses nothing.
void first_press(const std::filesystem::path& data) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD, desc.naxes = SDL_GAMEPAD_AXIS_COUNT, desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.vendor_id = 0x045e, desc.product_id = 0x0b12, desc.name = "Xbox Wireless Controller";
    const SDL_JoystickID pad = SDL_AttachVirtualJoystick(&desc);
    SDL_Joystick* const joystick = SDL_OpenJoystick(pad);
    qilin::host::Display::Options o;
    o.width = 1280, o.height = 720;
    qilin::host::Display display(o);
    mkdd::Settings settings = mkdd::default_settings();
    settings.menu_language = "en", settings.first_start = false, settings.touch = mkdd::TouchControls::off;
    settings.lan_peers = "capture-peer.invalid:27600";
    mkdd::Menu::forced_scale = 1;
    const auto fixture = data / ("report-test-" + std::to_string(SDL_GetTicksNS()));
    std::filesystem::create_directories(fixture);
    const auto log_file = fixture / "current.log";
    qilin::rt::write_file_atomically(log_file, "current report log marker");
    qilin::rt::write_file_atomically(fixture / "mkdd.log", "old report log marker");
    mkdd::Menu menu(display, settings, fixture, log_file);
    const SDL_WindowID window = SDL_GetWindowID(static_cast<SDL_Window*>(display.sdl_window()));
    const auto check = [](bool ok, const char* what) {
        if (!ok) std::printf("CHECK %s\n", what), ++g_wrong;
    };
    settings.players[0].controller = "guid:a:1:0";
    mkdd::MenuProbe::start_binding(menu);
    check(mkdd::MenuProbe::binding_ready(menu), "the assigned controller can bind a control");
    ++g_pad_revision;
    check(!mkdd::MenuProbe::binding_ready(menu) && mkdd::MenuProbe::binding_cancelled(menu),
          "a controller remap cancels an in-progress binding before using the new layout");
    g_pad_revision = 0;
    settings.players[0].controller.clear();
    g_pad_buttons = 0;
    menu.tick();
    g_pad_buttons = qilin::host::kPadA | qilin::host::kPadLB;
    {
        auto& worker = qilin::host::file_writes();
        auto release = std::make_shared<std::atomic<bool>>(false);
        worker.post([release]() -> std::string {
            while (!*release) SDL_Delay(1);
            return {};
        });
        SDL_Event f9{};
        f9.type = SDL_EVENT_KEY_DOWN;
        f9.key.windowID = window;
        f9.key.key = SDLK_F9;
        mkdd::MenuProbe::send(menu, f9);
        check(mkdd::MenuProbe::capturing(menu), "F9 starts a report while unrelated file work is pending");
        g_capture_pixels = true;  // A previous picture exists, but no new frame arrived for this report.
        mkdd::MenuProbe::expire_report(menu);
        menu.tick();
        g_capture_pixels = false;
        mkdd::MenuProbe::send(menu, f9);
        check(!mkdd::MenuProbe::capturing(menu), "F9 doesn't queue another report while one is waiting to save");
        *release = true;
        check(worker.wait(std::chrono::seconds(5)), "the first report finishes saving");
        mkdd::MenuProbe::send(menu, f9);
        check(mkdd::MenuProbe::capturing(menu), "F9 starts another report after the previous one is saved");
        menu.frame_shown();  // an unreadable newly presented frame
        g_capture_pixels = true;
        menu.frame_shown();
        g_capture_pixels = false;
        menu.device_lost();
        check(!mkdd::MenuProbe::capturing(menu) && worker.wait(std::chrono::seconds(5)),
              "graphics recovery finishes saving the frames collected on the previous device");
        unsigned archives = 0;
        bool contains_frame = false, no_stale_frame = false;
        for (const auto& file : std::filesystem::directory_iterator(fixture / "captures")) {
            std::string bytes;
            if (file.path().extension() != ".tar" || !qilin::rt::read_file(file.path(), bytes)) continue;
            ++archives;
            check(bytes.contains("current report log marker") && !bytes.contains("old report log marker") &&
                      !bytes.contains("capture-peer.invalid"), "captures include the current log and omit configured LAN peers from settings");
            contains_frame |= bytes.contains("frames captured: 1") && bytes.contains("frames requested: 4") &&
                              bytes.contains("failed frame readbacks: 1") && bytes.contains("capture ended when the graphics device was lost");
            no_stale_frame |= bytes.contains("frames captured: 0") &&
                              bytes.contains("capture ended after a second without a newly displayed frame") && !bytes.contains("frame_1.png");
        }
        check(archives == 2 && contains_frame, "the partial report describes the graphics loss and has one saved picture");
        check(no_stale_frame, "a report that times out cannot attach the picture from before it started");
        menu.device_renewed();
    }
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const auto frames = [&](int count) {
        for (; count; --count) mkdd::MenuProbe::again(menu), menu.tick(), textures_made();
    };
    const auto enter = [&](bool down, bool repeat) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP, e.key.windowID = window;
        e.key.scancode = SDL_SCANCODE_RETURN, e.key.key = SDLK_RETURN, e.key.down = down, e.key.repeat = repeat;
        mkdd::MenuProbe::send(menu, e);
    };
    const auto move = [&](float x, float y) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_MOTION, e.motion.windowID = window, e.motion.x = x, e.motion.y = y;
        mkdd::MenuProbe::send(menu, e), frames(2);
    };
    const auto click = [&](float x, float y) {
        move(x, y);
        for (const bool down : {true, false}) {
            SDL_Event e{};
            e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP, e.button.windowID = window;
            e.button.button = SDL_BUTTON_LEFT, e.button.down = down, e.button.x = x, e.button.y = y;
            mkdd::MenuProbe::send(menu, e), frames(2);
        }
    };
    const auto a_button = [&](bool down) {
        SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, down), SDL_UpdateJoysticks(), frames(2);
    };
    ImGui::GetIO().ConfigInputTrickleEventQueue = false;
    check(joystick != nullptr, "a controller is there");
    a_button(true);
    mkdd::MenuProbe::open(menu), frames(40);
    check((ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) && ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown), "the menu reads the controller");
    check(g.OpenPopupStack.Size == 0 && !mkdd::MenuProbe::closes(menu), "A held since the game presses nothing in the menu");
    a_button(false);
    check(g.NavCursorVisible && g.NavId, "the menu opens with something highlighted");
    for (int way = 0; way < 3; ++way) {
        const ImGuiWindow& w = *ImGui::FindWindowByName("Settings");
        click(w.WorkRect.Max.x - 10, w.WorkRect.Min.y + 10);  // (Quit the game, at the right of the first line)
        check(g.OpenPopupStack.Size == 1, "a click opens the question");
        if (way == 1) move(200, 600), move(220, 610);
        if (way == 2) click(5, 715);
        for (int i = 0; i < 40; ++i) enter(true, true), frames(1);
        check(g.OpenPopupStack.Size == 1, "Enter held since the game answers nothing");
        enter(false, false), frames(2);
        enter(true, false), frames(2), enter(false, false), frames(2);
        check(g.OpenPopupStack.Size == 0 && !mkdd::MenuProbe::quits(menu), "the first press of Enter keeps playing");
        // The same with a controller's A, held as the question comes up, then pressed.
        a_button(true);
        click(w.WorkRect.Max.x - 10, w.WorkRect.Min.y + 10);
        if (way == 1) move(200, 600), move(220, 610);
        if (way == 2) click(5, 715);
        frames(40);
        check(g.OpenPopupStack.Size == 1, "A held since before the question answers nothing");
        a_button(false), a_button(true), a_button(false);
        check(g.OpenPopupStack.Size == 0 && !mkdd::MenuProbe::quits(menu), "the first press of A keeps playing");
    }
    // A save dragged onto the window: the menu is there with it, at the Game page; another file changes nothing.
    const auto drop = [&](const char* path) {
        SDL_Event e{};
        e.type = SDL_EVENT_DROP_FILE, e.drop.windowID = window, e.drop.data = path;
        mkdd::MenuProbe::send(menu, e), frames(6);
    };
    mkdd::MenuProbe::turn(menu, 0), frames(3);
    drop("C:/Saves/disc.iso");
    check(mkdd::MenuProbe::page(menu) == 0 && !*mkdd::MenuProbe::import_path(menu), "another file dropped on the window changes nothing");
    drop("C:/Saves/My kart.GCI");
    check(mkdd::MenuProbe::page(menu) == 2 && std::string(mkdd::MenuProbe::import_path(menu)) == "C:/Saves/My kart.GCI", "a save dropped on the window is filled in to import");
    // An earlier save restored: asked first, and the first press of Enter changes nothing.
    mkdd::MenuProbe::ask_restore(menu, data / "save-backups" / "none.bak", "Card A: MarioKart Double Dash!! / 2026-12-24 20:15:31"), frames(6);
    check(g.OpenPopupStack.Size == 1, "a restore is asked about");
    enter(true, false), frames(2), enter(false, false), frames(2);
    check(g.OpenPopupStack.Size == 0 && !mkdd::MenuProbe::asks_restore(menu) && !mkdd::save_restore_pending(data), "the first press of Enter restores nothing");
    SDL_CloseJoystick(joystick), SDL_DetachVirtualJoystick(pad);
    (void)qilin::host::file_writes().wait(std::chrono::seconds(5));
}

// The player's own keys and buttons, pressed as main.cpp's loop sees them (input.cpp's reset_held, hotkeys.hpp) and given
// to the menu; the readout as its first line only; and what the open menu has to say, on the screen.
void own_keys(const std::filesystem::path& data) {
    qilin::host::Display::Options o;
    o.width = 1280, o.height = 720;
    qilin::host::Display display(o);
    mkdd::Settings settings = mkdd::default_settings();
    settings.menu_language = "en", settings.first_start = false, settings.touch = mkdd::TouchControls::off;
    mkdd::Menu::forced_scale = 1;
    mkdd::Menu menu(display, settings, data);
    const auto check = [](bool ok, const char* what) {
        if (!ok) std::printf("OWN KEYS %s\n", what), ++g_wrong;
    };
    const auto frames = [&](int count) {
        for (; count; --count) mkdd::MenuProbe::again(menu), menu.tick(), textures_made();
    };
    std::vector<mkdd::BoundInput> bound[mkdd::kHotkeyCount];
    for (unsigned h = 0; h < mkdd::kHotkeyCount; ++h) {
        bound[h].push_back({mkdd::Binding::kKey, 0, int(SDL_SCANCODE_KP_1) + int(h)});
        if (h == mkdd::kHotLouder) bound[h].push_back({mkdd::Binding::kPad, qilin::host::kPadLB, -1});
    }
    bool down[SDL_SCANCODE_COUNT] = {};
    qilin::host::PadState pads[2];
    mkdd::HotkeyPresses presses;
    bool blocked = false;
    const auto pass = [&] {
        mkdd::KeySource keys;
        keys.down = down, keys.count = SDL_SCANCODE_COUNT;
        bool held[mkdd::kHotkeyCount];
        for (unsigned h = 0; h < mkdd::kHotkeyCount; ++h) held[h] = mkdd::reset_held(bound[h], pads, 2, keys);
        const uint32_t fresh = presses.look(held, blocked);
        for (unsigned h = 0; h < mkdd::kHotkeyCount; ++h)
            if (fresh >> h & 1) menu.hotkey(h);
    };
    const auto press = [&](unsigned h) {  // held for twenty passes, then let go
        down[int(SDL_SCANCODE_KP_1) + int(h)] = true;
        for (int i = 0; i < 20; ++i) pass();
        down[int(SDL_SCANCODE_KP_1) + int(h)] = false;
        pass();
    };
    settings.volume = 50, settings.muted = true;
    press(mkdd::kHotLouder);
    check(settings.volume == 60 && !settings.muted && mkdd::MenuProbe::note(menu).find("60") != std::string::npos, "a key held turns the sound up once, on, and says so");
    pads[1].connected = true, pads[1].buttons = qilin::host::kPadLB;
    pass(), pass();
    pads[1].buttons = 0, pass();
    check(settings.volume == 70, "a button of any controller does too");
    for (int i = 0; i < 12; ++i) press(mkdd::kHotQuieter);
    check(settings.volume == 0, "quieter stops at nothing");
    for (int i = 0; i < 12; ++i) press(mkdd::kHotLouder);
    check(settings.volume == 100, "louder at all of it");
    blocked = true, press(mkdd::kHotQuieter), blocked = false, pass();
    check(settings.volume == 100, "a press that closed the menu does nothing more");
    settings.performance_overlay = false;
    press(mkdd::kHotFrameTimes);
    check(settings.performance_overlay, "the frame times come");
    press(mkdd::kHotFrameTimes);
    check(!settings.performance_overlay, "and go");
    settings.scale = 3, settings.smaa = true;
    press(mkdd::kHotOriginal);
    check(settings.enhanced_display && settings.scale == 1 && !settings.smaa, "the original picture");
    press(mkdd::kHotOriginal);
    check(!settings.enhanced_display && settings.scale == 3 && settings.smaa, "and the player's own back");
    press(mkdd::kHotScreenshot);
    (void)qilin::host::file_writes().wait(std::chrono::seconds(5));
    frames(2);
    check(!mkdd::MenuProbe::note(menu).empty(), "a screenshot is answered with a word (where it went, or why not)");
    check(!mkdd::MenuProbe::opens(menu), "none of these opens the menu");
    press(mkdd::kHotMenu);
    check(mkdd::MenuProbe::opens(menu), "the menu's own key does");
    mkdd::MenuProbe::back(menu);

    // The readout: whole, and as its first line.
    settings.performance_overlay = true, settings.overlay_short = false;
    menu.set_frame_details({"processor 6.1 ms, graphics 9.8 ms"});
    frames(4);
    const ImGuiWindow* readout = ImGui::FindWindowByName("##frame times");
    const float whole = readout ? readout->Size.y : 0;
    settings.overlay_short = true;
    frames(4);
    check(readout && readout->Size.y > ImGui::GetFontSize() && readout->Size.y < 3 * ImGui::GetFontSize() && whole > 3 * readout->Size.y, "the frame rate alone is one line");
    settings.performance_overlay = false;

    // The speed and what is pressed: in every view while a race is driven, and only then.
    namespace readouts = mkdd::readouts;
    const auto quads = [&] { frames(6); std::this_thread::sleep_for(std::chrono::milliseconds(60)); frames(2); return ImGui::GetBackgroundDrawList()->VtxBuffer.Size; };
    settings.speedometer = mkdd::Speedometer::kmh, settings.show_inputs = true;
    readouts::g_views = 2, readouts::g_kmh[0] = 87.4f, readouts::g_kmh[1] = 12, readouts::g_driving = false;
    for (auto& p : readouts::g_pressed) p = readouts::packed({true, mkdd::kGcA | mkdd::kGcR, 80, 0, 0, 0, 0, 255});
    const bool paused = menu.is_open();
    readouts::g_driving = true;
    const int both = quads();
    readouts::g_views = 1;
    const int one = quads();
    settings.show_inputs = false;
    const int speed = quads();
    float lowest = 0, highest = 1e9f;
    for (const ImDrawVert& at : ImGui::GetBackgroundDrawList()->VtxBuffer) lowest = std::max(lowest, at.pos.y), highest = std::min(highest, at.pos.y);
    check(!paused && both > one && one > speed && speed > 0 && highest > 720 * 0.85f && lowest <= 720, "the speed and what is pressed stand at each view's lower edge");
    settings.speedometer = mkdd::Speedometer::off;
    // What is said: out of the way of the game's lap counter in the lower left corner while a race is driven.
    menu.notify("Lap 1: 0:53.517");
    frames(4);
    const ImGuiWindow* said = ImGui::FindWindowByName("##hint");
    check(said && said->Active && said->Pos.y < 720 * 0.1f && std::abs(said->Pos.x + said->Size.x / 2 - 640) < 4, "in a race, a word is at the top in the middle");
    readouts::g_driving = false;
    frames(4);
    check(said && said->Active && said->Pos.y > 720 * 0.8f && said->Pos.x < 100, "and elsewhere in the lower left corner");
    mkdd::MenuProbe::quiet(menu);

    // What the open menu says: over the page, wherever that is scrolled to.
    mkdd::MenuProbe::open(menu);
    mkdd::MenuProbe::quiet(menu);
    frames(4);
    const ImGuiWindow* note = ImGui::FindWindowByName("##page note");
    check(!note || !note->Active, "nothing to say, nothing shown");
    const auto key = [&](SDL_Scancode code) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN, e.key.windowID = SDL_GetWindowID(static_cast<SDL_Window*>(display.sdl_window()));
        e.key.scancode = code, e.key.key = SDL_GetKeyFromScancode(code, SDL_KMOD_NONE, false), e.key.down = true;
        mkdd::MenuProbe::send(menu, e);
        frames(3);
    };
    mkdd::MenuProbe::capture(menu, 0);
    key(SDL_SCANCODE_F3);
    note = ImGui::FindWindowByName("##page note");
    check(mkdd::MenuProbe::captures(menu) && mkdd::MenuProbe::note(menu).find("F3") != std::string::npos, "a key of the program's own is refused with a word, and another waited for");
    check(note && note->Active && note->Pos.y >= 0 && note->Pos.y + note->Size.y <= 720 && note->Pos.x >= 0 && note->Pos.x + note->Size.x <= 1280, "the word is on the screen");
    key(SDL_SCANCODE_RETURN);  // (Start's, by default)
    check(!mkdd::MenuProbe::captures(menu) && mkdd::MenuProbe::note(menu).find("moved here from") != std::string::npos, "a key that leaves another control is said");
    (void)qilin::host::file_writes().wait(std::chrono::seconds(5));
}

}  // namespace

int main(int argc, char** argv) {
    const bool bench = argc > 1 && std::strcmp(argv[1], "--bench") == 0;
    const std::filesystem::path out = argc > 1 && !bench ? qilin::native_path(argv[1]) : std::filesystem::path();
    const std::string only = argc > 2 ? argv[2] : "";
    const std::filesystem::path data = std::filesystem::temp_directory_path() / "mkdd_menu_view";
    std::filesystem::create_directories(data);
    if (!out.empty()) std::filesystem::create_directories(out);
    vkDeviceWaitIdle = [](VkDevice) { return VK_SUCCESS; };  // (the menu waits for the device as it ends)
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) return std::printf("SDL: %s\n", SDL_GetError()), 1;
    for (const Screen& screen : kScreens) {
        for (const char* language : mkdd::kMenuLanguages) {
            if (bench && (std::strcmp(language, "de") || std::strcmp(screen.name, "720p"))) continue;
            const std::string base = std::string(screen.name) + "-" + language;
            if (!only.empty() && base.find(only) == std::string::npos) continue;
            qilin::host::Display::Options o;
            o.width = uint32_t(screen.w), o.height = uint32_t(screen.h);
            qilin::host::Display display(o);
            mkdd::Settings settings = mkdd::default_settings();
            settings.menu_language = language, settings.menu_scale = screen.zoom;
            settings.touch = screen.inches > 0 ? mkdd::TouchControls::on : mkdd::TouchControls::off;
            settings.hud_placement = mkdd::HudPlacement::custom, settings.fsr = true, settings.frame_rate = mkdd::FrameRate::custom;
            settings.look = qilin::host::Look::crt, settings.lan = true, settings.first_start = false;
            mkdd::Menu::forced_scale = screen.scale;
            mkdd::Menu menu(display, settings, data);
            auto* window = static_cast<SDL_Window*>(display.sdl_window());
            const auto look = [&](const std::string& what, int w, int h) {
                float worst = 0;
                for (int i = 0; i < 4; ++i) mkdd::MenuProbe::again(menu), menu.tick(), textures_made();
                const std::string name = base + "-" + what;
                if (const unsigned cut = cut_letters(worst)) std::printf("CUT  %s: %u letters, by up to %.0f pixels\n", name.c_str(), cut, double(worst)), ++g_wrong;
                if (out.empty()) return;
                std::string error;
                const std::filesystem::path file = out / (name + ".png");
                std::filesystem::remove(file);
                const std::vector<uint8_t> picture = paint(w, h);
                if (qilin::host::save_new_png(file, uint32_t(w), uint32_t(h), picture.data(), error) != qilin::host::NewPng::written) std::printf("%s: %s\n", name.c_str(), error.c_str());
            };
            // Over the game: the touch controls, the hint and the readout.
            settings.performance_overlay = true;
            mkdd::MenuProbe::hint(menu, true);
            menu.set_frame_details({"processor 6.1 ms, graphics 9.8 ms"});
            if (bench) {
                Bench::run("readout, hint, touch", menu);
                settings.touch = mkdd::TouchControls::off, mkdd::MenuProbe::hint(menu, false);
                Bench::run("readout", menu);
                settings.performance_overlay = false, settings.touch = mkdd::TouchControls::on;
                Bench::run("touch", menu);
            } else {
                look("game", screen.w, screen.h);
                mkdd::MenuProbe::hint(menu, false);
                menu.notify(mkdd::filled("{0} isn't there or won't open: the system's default plays instead.", "Speakers (Realtek High Definition Audio)"));
                look("word", screen.w, screen.h);
            }
            if (screen.inches > 0) {  // a finger's target: 7 mm across at least, and none over another
                const float mm = screen.inches * 25.4f / std::hypot(float(screen.w), float(screen.h));
                const mkdd::TouchLayout& t = mkdd::MenuProbe::touch(menu);
                for (unsigned c = 0; c < mkdd::TouchLayout::kControls; ++c)
                    if (2 * t.at(c).radius * mm < 7.0f) std::printf("TINY %s: %s is %.1f mm across\n", base.c_str(), mkdd::TouchLayout::kNames[c], double(2 * t.at(c).radius * mm)), ++g_wrong;
            }
            settings.performance_overlay = false;
            mkdd::MenuProbe::hint(menu, false);
            mkdd::MenuProbe::given_up(menu);
            mkdd::MenuProbe::open(menu);
            static constexpr const char* kPages[] = {"controls", "display", "gamepage"};
            for (int page = 0; page < 3; ++page) {
                if (page) mkdd::MenuProbe::turn(menu, page);
                for (int i = 0; i < 2; ++i) mkdd::MenuProbe::again(menu), menu.tick(), textures_made();
                if (mkdd::MenuProbe::page(menu) != page) std::printf("PAGE %s: page %d, not %d\n", base.c_str(), mkdd::MenuProbe::page(menu), page), ++g_wrong;
                if (bench) {
                    Bench::run(kPages[page], menu);
                    continue;
                }
                if (page == 2) menu.set_sound_from(mkdd::Menu::SoundFrom::standing_in), settings.sound_device = "Speakers (Realtek High Definition Audio)";
                if (page == 2) {  // (and a language chosen: the restart it waits for is offered)
                    if (mkdd::MenuProbe::restart_offered(menu)) std::printf("RESTART %s: offered with nothing chosen\n", base.c_str()), ++g_wrong;
                    settings.language = 1, mkdd::MenuProbe::note_start(menu, mkdd::filled("Settings could not be saved ({0}): not restarted.", "No space left on device"));
                    if (!mkdd::MenuProbe::restart_offered(menu)) std::printf("RESTART %s: not offered\n", base.c_str()), ++g_wrong;
                }
                if (page == 1 && !settings.texture_load) {  // a pack with a file of it that is left out, and one there
                    std::error_code pack_ec;
                    const std::filesystem::path pack = data / "textures" / "load";
                    std::filesystem::create_directories(pack, pack_ec);
                    std::ofstream(pack / "readme.dds") << "x";
                    mkdd::gx::set_texture_packs(pack, {}), mkdd::gx::wait_texture_packs();
                    settings.texture_load = true;
                    if (const auto s = mkdd::gx::texture_pack_stats(); !s.read || s.files || s.others != 1) std::printf("PACK %s: the folder isn't told as it is\n", base.c_str()), ++g_wrong;
                }
                if (page == 0) look("screen", screen.w, screen.h);
                // The whole page at that width, as if the screen were tall enough.
                const int tall = int(2600.0f * screen.scale * float(screen.zoom) / 100.0f);
                SDL_SetWindowSize(window, screen.w, tall);
                look(kPages[page], screen.w, tall);
                if (page == 2) {  // (and its question, in the window as it is)
                    SDL_SetWindowSize(window, screen.w, screen.h);
                    mkdd::MenuProbe::ask_restore(menu, data / "none.bak", "Card A: MarioKart Double Dash!! / 2026-12-24 20:15:31");
                    look("restore", screen.w, screen.h);
                    mkdd::MenuProbe::ask_restore(menu, {}, "");
                }
                SDL_SetWindowSize(window, screen.w, screen.h);
            }
            if (!bench) mkdd::MenuProbe::arrange(menu), look("arrange", screen.w, screen.h);
            (void)qilin::host::file_writes().wait(std::chrono::seconds(5));
        }
    }
    if (!bench && only.empty()) first_press(data), own_keys(data);
    SDL_Quit();
    if (!bench) std::printf(g_wrong ? "%d faults\n" : "all shown whole\n", g_wrong);
    return g_wrong ? 1 : 0;
}
