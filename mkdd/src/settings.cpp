#include "settings.hpp"
#include "lan.hpp"
#include "menu_text.hpp"
#include "touch_layout.hpp"
#include "qilin/host/settings_storage.hpp"

#include <map>
#include <mutex>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <set>
#include <span>
#include <system_error>
#include <utility>

#include "qilin/host/file_worker.hpp"
#include "qilin/host/pad.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/system.hpp"

namespace mkdd {
namespace host = qilin::host;

namespace {

constexpr const char* kControlNames[kControlCount] = {"a", "b", "x", "y", "z", "l", "r", "start", "up", "down", "left", "right",
                                                      "stick_up", "stick_down", "stick_left", "stick_right",
                                                      "c_up", "c_down", "c_left", "c_right", "stick_half"};
constexpr const char* kControlLabels[kControlCount] = {
    "A", "B", "X", "Y", "Z", "L (trigger)", "R (trigger)", "Start", "D-pad up", "D-pad down", "D-pad left", "D-pad right",
    "Stick up", "Stick down", "Stick left", "Stick right", "C-stick up", "C-stick down", "C-stick left", "C-stick right",
    "Stick half way (held)"};
struct PadName {
    const char* name;   // in the file
    const char* label;  // in the menu
    uint32_t bit;
};
constexpr PadName kPadNames[] = {
    {"Up", "Pad Up", host::kPadUp},       {"Down", "Pad Down", host::kPadDown},  {"Left", "Pad Left", host::kPadLeft},
    {"Right", "Pad Right", host::kPadRight}, {"A", "Pad A", host::kPadA},           {"B", "Pad B", host::kPadB},
    {"X", "Pad X", host::kPadX},          {"Y", "Pad Y", host::kPadY},           {"Start", "Pad Start", host::kPadStart},
    {"Back", "Pad Back", host::kPadBack}, {"Guide", "Pad Guide", host::kPadGuide},
    {"LB", "Pad LB", host::kPadLB},       {"RB", "Pad RB", host::kPadRB},        {"LT", "Pad LT", host::kPadLT},
    {"RT", "Pad RT", host::kPadRT},       {"L3", "Pad L3", host::kPadL3},        {"R3", "Pad R3", host::kPadR3},
    {"LSUp", "Left stick up", host::kPadLSUp},       {"LSDown", "Left stick down", host::kPadLSDown},
    {"LSLeft", "Left stick left", host::kPadLSLeft}, {"LSRight", "Left stick right", host::kPadLSRight},
    {"RSUp", "Right stick up", host::kPadRSUp},       {"RSDown", "Right stick down", host::kPadRSDown},
    {"RSLeft", "Right stick left", host::kPadRSLeft}, {"RSRight", "Right stick right", host::kPadRSRight},
    {"Misc", "Pad Share", host::kPadMisc},           {"P1", "Pad paddle P1", host::kPadP1},  {"P2", "Pad paddle P2", host::kPadP2},
    {"P3", "Pad paddle P3", host::kPadP3},           {"P4", "Pad paddle P4", host::kPadP4},  {"Touchpad", "Pad touchpad", host::kPadTouchpad},
};
// The pad inputs' names, for a message: from the table, so an input added there is named here too.
std::string pad_list() {
    std::string out;
    for (const PadName& p : kPadNames) out += (out.empty() ? "" : " ") + std::string(p.name);
    return out;
}

constexpr bool settings_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v';
}

constexpr bool settings_digit(char ch) { return ch >= '0' && ch <= '9'; }

bool decimal_digits(std::string_view digits, size_t max_digits, unsigned& value) {
    if (digits.empty() || digits.size() > max_digits) return false;
    value = 0;
    for (const char digit : digits) {
        if (!settings_digit(digit)) return false;
        value = value * 10 + unsigned(digit - '0');
    }
    return true;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && settings_space(s[a])) ++a;
    while (b > a && settings_space(s[b - 1])) --b;
    return s.substr(a, b - a);
}
std::string lower(std::string s) {
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch + ('a' - 'A'));
    return s;
}

// A list of inputs split at its commas. The comma key is written key:, (the settings menu binds it
// by its SDL name): a "key:" that a comma ends, with nothing but spaces before the next comma or
// the end, takes that comma as its name. So does "key:Keypad" (the keypad's comma is "Keypad ,").
std::vector<std::string> input_items(const std::string& value) {
    std::vector<std::string> items;
    for (size_t at = 0;;) {
        size_t comma = value.find(',', at);
        std::string item = value.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        if (comma != std::string::npos && (lower(trim(item)) == "key:" || lower(trim(item)) == "key:keypad")) {
            const size_t next = value.find(',', comma + 1);
            if (trim(value.substr(comma + 1, next == std::string::npos ? std::string::npos : next - comma - 1)).empty())
                item += ',', comma = next;
        }
        items.push_back(std::move(item));
        if (comma == std::string::npos) return items;
        at = comma + 1;
    }
}

bool parse_binding(const std::string& text, Binding& b, std::string& why) {
    const std::string t = trim(text);
    const std::string l = lower(t);
    if (l == "mouse") {
        b = {Binding::kMouse, 0, {}};
        return true;
    }
    const size_t colon = t.find(':');
    if (colon == std::string::npos) {
        why = "'" + t + "' isn't an input: write pad:<input>, key:<key> or mouse";
        return false;
    }
    const std::string kind = lower(trim(t.substr(0, colon))), name = trim(t.substr(colon + 1));
    if (kind == "pad") {
        for (const PadName& p : kPadNames)
            if (lower(name) == lower(p.name)) {
                b = {Binding::kPad, p.bit, {}};
                return true;
            }
        why = "'" + name + "' isn't a pad input (" + pad_list() + ")";
        return false;
    }
    if (kind == "key") {
        if (name.empty()) {
            why = "key: needs a key's name";
            return false;
        }
        if (key_reserved(name)) {
            why = "key:" + name + " is kept for the program (Escape and F1 open the settings menu, F3 the frame times, F9 "
                  "captures frames for a report, F11 is full screen)";
            return false;
        }
        b = {Binding::kKey, 0, name};
        return true;
    }
    why = "'" + kind + "' isn't a kind of input (pad, key, mouse)";
    return false;
}

// A comma-separated list of inputs (empty items skipped).
bool parse_bindings(const std::string& value, std::vector<Binding>& out, std::string& why) {
    std::vector<Binding> list;  // (all or nothing: a bad list leaves the control as it was)
    for (const std::string& item : input_items(value)) {
        if (trim(item).empty()) continue;
        Binding b;
        if (!parse_binding(item, b, why)) return false;
        list.push_back(b);
    }
    out = std::move(list);
    return true;
}

Binding pad(uint32_t bit) { return {Binding::kPad, bit, {}}; }
Binding key(const char* name) { return {Binding::kKey, 0, name}; }

const char* scaling_name(host::Scaling s) {
    switch (s) {
        case host::Scaling::integer: return "integer";
        case host::Scaling::stretch: return "stretch";
        case host::Scaling::fit: break;
    }
    return "fit";
}
// In their enumerations' order.
// A LOD bias in quarters as the file writes it: "0", "-0.5", "1.25".
// Without the C library's locale (where a comma is the decimal point, %g wrote "-0,5" and strtod
// stopped at the "."): always a point.
std::string lod_text(int quarters) {
    static constexpr const char* kFractions[] = {"", ".25", ".5", ".75"};
    const int whole = std::abs(quarters) / 4, part = std::abs(quarters) % 4;
    return (quarters < 0 ? "-" : "") + std::to_string(whole) + kFractions[part];
}
// "-0.5", "1", "+0.25", ".75" (a comma taken for the point too, as such players write it) to
// quarters; false for anything else, or what isn't a whole number of quarters.
bool lod_quarters(const std::string& v, int& out) {
    size_t at = 0;
    const bool negative = at < v.size() && v[at] == '-';
    if (at < v.size() && (v[at] == '-' || v[at] == '+')) ++at;
    long long whole = 0;
    size_t digits = 0;
    for (; at < v.size() && v[at] >= '0' && v[at] <= '9' && whole < 1000; ++at, ++digits) whole = whole * 10 + (v[at] - '0');
    long long fraction = 0, scale = 1;  // fraction / scale, to eighteen places at most
    if (at < v.size() && (v[at] == '.' || v[at] == ',')) {
        for (++at; at < v.size() && v[at] >= '0' && v[at] <= '9'; ++at, ++digits)
            if (scale < 1'000'000'000'000'000'000LL) fraction = fraction * 10 + (v[at] - '0'), scale *= 10;
            else if (v[at] != '0') return false;
    }
    if (digits == 0 || at != v.size() || whole >= 1000 || fraction * 4 % scale != 0) return false;
    const long long q = whole * 4 + fraction * 4 / scale;
    out = int(negative ? -q : q);
    return true;
}
constexpr const char* kFrameRates[] = {"original", "display", "unlimited"};
constexpr const char* kColourAids[] = {"off", "protan", "deutan", "tritan"};
constexpr const char* kFsr3Modes[] = {"off", "native", "quality", "balanced", "performance"};
constexpr const char* kHuds[] = {"edges", "middle", "stretched"};
constexpr const char* kHudPlacements[] = {"original", "custom"};
constexpr const char* kSpeedometers[] = {"off", "kmh", "mph"};
constexpr const char* kLowEndGpu[] = {"auto", "on", "off"};
constexpr const char* kOutputs[] = {"stereo", "surround", "device"};

}  // namespace

constexpr const char* kHotkeyNames[kHotkeyCount] = {"open_menu", "screenshot", "frame_times", "volume_down", "volume_up", "original_picture", "hud"};
constexpr const char* kHotkeyLabels[kHotkeyCount] = {"Settings menu", "Screenshot", "Frame times on and off", "Quieter", "Louder", "Original picture on and off", "HUD on and off"};
const char* hotkey_name(unsigned h) { return kHotkeyNames[h]; }
const char* hotkey_label(unsigned h) { return kHotkeyLabels[h]; }

const char* control_name(Control c) { return kControlNames[c]; }
const char* control_label(Control c) { return kControlLabels[c]; }

const char* pad_button_name(uint32_t bit) {
    for (const PadName& p : kPadNames)
        if (p.bit == bit) return p.name;
    return nullptr;
}

bool key_reserved(const std::string& name) {
    const std::string l = lower(trim(name));
    return l == "escape" || l == "f1" || l == "f3" || l == "f9" || l == "f11";
}

std::string binding_text(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse: return "mouse";
        case Binding::kKey: return "key:" + b.key;
        case Binding::kPad:
            if (const char* n = pad_button_name(b.pad)) return std::string("pad:") + n;
    }
    return "?";
}

const char* pad_label(uint32_t bit, PadStyle style) {
    struct Printed {
        uint32_t bit;
        const char* playstation;
        const char* nintendo;
        const char* gamecube;
    };
    static constexpr Printed kPrinted[] = {
        {host::kPadA, "Cross", "A", "A"},           {host::kPadB, "Circle", "X", "X"},
        {host::kPadX, "Square", "B", "B"},          {host::kPadY, "Triangle", "Y", "Y"},
        {host::kPadLB, "L1", "L", nullptr},         {host::kPadRB, "R1", "R", "Z"},
        {host::kPadLT, "L2", "ZL", "L"},            {host::kPadRT, "R2", "ZR", "R"},
        {host::kPadStart, "Options", "+", "Start"}, {host::kPadBack, "Create / Share", "-", nullptr},
        {host::kPadGuide, "PS", "Home", nullptr},   {host::kPadMisc, "Mute", "Capture", nullptr},
        {host::kPadLSUp, nullptr, nullptr, "Stick up"},     {host::kPadLSDown, nullptr, nullptr, "Stick down"},
        {host::kPadLSLeft, nullptr, nullptr, "Stick left"}, {host::kPadLSRight, nullptr, nullptr, "Stick right"},
        {host::kPadRSUp, nullptr, nullptr, "C-stick up"},     {host::kPadRSDown, nullptr, nullptr, "C-stick down"},
        {host::kPadRSLeft, nullptr, nullptr, "C-stick left"}, {host::kPadRSRight, nullptr, nullptr, "C-stick right"},
    };
    for (const Printed& p : kPrinted)
        if (p.bit == bit)
            if (const char* own = style == PadStyle::playstation ? p.playstation : style == PadStyle::nintendo ? p.nintendo : style == PadStyle::gamecube ? p.gamecube : nullptr)
                return own;
    for (const PadName& p : kPadNames)
        if (p.bit == bit) return p.label;
    return "?";
}

std::string binding_label(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse: return "Mouse";
        case Binding::kKey: return b.key;
        case Binding::kPad:
            return pad_label(b.pad, PadStyle::xbox);
    }
    return "?";
}

// The pad by where its buttons are, not by their letters: the GameCube's A is
// the large button under the thumb (an Xbox pad's A), B below and to its left
// (X), X to its right (B), Y above (Y); Z is a shoulder button, L and R the
// triggers. A pad lettered like a Nintendo one (a Switch Pro controller, Joy-Cons) goes by its
// letters instead, so its A, B, X and Y play the GameCube's (pad.hpp, face_buttons). The keyboard
// plays the first port.
void default_controls(Settings& s, unsigned player) {
    auto& c = s.players[player].controls;
    const bool keys = player == 0;
    const auto set = [&](Control which, std::initializer_list<uint32_t> pads, const char* name) {
        c[which].clear();
        for (uint32_t bit : pads) c[which].push_back(pad(bit));
        if (keys) c[which].push_back(key(name));
    };
    set(kCtlA, {host::kPadA}, "X");
    set(kCtlB, {host::kPadX}, "Z");
    set(kCtlX, {host::kPadB}, "C");
    set(kCtlY, {host::kPadY}, "S");
    set(kCtlZ, {host::kPadRB, host::kPadLB}, "D");
    set(kCtlL, {host::kPadLT}, "A");
    set(kCtlR, {host::kPadRT}, "Space");
    set(kCtlStart, {host::kPadStart}, "Return");
    set(kCtlUp, {host::kPadUp}, "T");
    set(kCtlDown, {host::kPadDown}, "G");
    set(kCtlLeft, {host::kPadLeft}, "F");
    set(kCtlRight, {host::kPadRight}, "H");
    set(kCtlStickUp, {host::kPadLSUp}, "Up");
    set(kCtlStickDown, {host::kPadLSDown}, "Down");
    set(kCtlStickLeft, {host::kPadLSLeft}, "Left");
    set(kCtlStickRight, {host::kPadLSRight}, "Right");
    set(kCtlCUp, {host::kPadRSUp}, "I");
    set(kCtlCDown, {host::kPadRSDown}, "K");
    set(kCtlCLeft, {host::kPadRSLeft}, "J");
    set(kCtlCRight, {host::kPadRSRight}, "L");
}

Settings default_settings() {
    Settings s;
#if defined(QILIN_ANDROID)
    s.frame_rate = FrameRate::original;
#endif
    for (unsigned p = 0; p < kPlayers; ++p) default_controls(s, p);
    return s;
}

void set_original_display(Settings& s, bool original) {
    if (original == bool(s.enhanced_display)) return;
    if (original) {
        s.enhanced_display = std::make_shared<Settings>(s);
        if (s.scaling == host::Scaling::stretch) s.scaling = host::Scaling::fit;
        s.anisotropy = 1;
        s.smaa = false;
        s.fsr = false;
        s.smooth = false;
        s.look = qilin::host::Look::plain;
        s.scale = 1;
        s.msaa = 1;
        s.fsr3 = Fsr3::off;
        s.fsr3_frame_generation = false;
        s.true_color = false;
        s.lod_bias = 0;
        s.draw_distance = 1;
        s.frame_rate = FrameRate::original;
        s.texture_load = false;
        s.aspect_w = 4;
        s.aspect_h = 3;
        s.hud_placement = Settings{}.hud_placement;
        s.hud_size = 100, s.hud_hidden = false, s.soft_bars = false;
        s.speedometer = Speedometer::off, s.show_inputs = false, s.camera_view = 100, s.whole_karts = false;
        s.brightness = s.contrast = s.gamma = s.saturation = 100;  // (the colour aid stays: a player who needs it can't compare without)
        return;
    }
    const auto enhanced = std::move(s.enhanced_display);
    s.scaling = enhanced->scaling;
    s.hud_size = enhanced->hud_size, s.hud_hidden = enhanced->hud_hidden, s.soft_bars = enhanced->soft_bars;
    s.speedometer = enhanced->speedometer, s.show_inputs = enhanced->show_inputs, s.camera_view = enhanced->camera_view, s.whole_karts = enhanced->whole_karts;
    s.anisotropy = enhanced->anisotropy;
    s.smaa = enhanced->smaa;
    s.fsr = enhanced->fsr;
    s.smooth = enhanced->smooth;
    s.look = enhanced->look;
    s.scale = enhanced->scale;
    s.msaa = enhanced->msaa;
    s.fsr3 = enhanced->fsr3;
    s.fsr3_frame_generation = enhanced->fsr3_frame_generation;
    s.true_color = enhanced->true_color;
    s.lod_bias = enhanced->lod_bias;
    s.draw_distance = enhanced->draw_distance;
    s.frame_rate = enhanced->frame_rate;
    s.texture_load = enhanced->texture_load;
    s.aspect_w = enhanced->aspect_w;
    s.aspect_h = enhanced->aspect_h;
    s.hud_placement = enhanced->hud_placement;
    s.brightness = enhanced->brightness, s.contrast = enhanced->contrast, s.gamma = enhanced->gamma, s.saturation = enhanced->saturation;
}

// Expand preset keys from older settings files.
static bool read_legacy_preset(Settings& s, const std::string& name) {
    if (name == "original" || name == "low-end") {  // the console's picture: 1x, its filtering (a Pi 4 does exactly this)
        s.scale = 1, s.anisotropy = 1, s.msaa = 1, s.vsync = true, s.smaa = false, s.fsr = false;
        s.true_color = name == "low-end";  // original: the console's 18-bit colour and its dither; low-end: 24 bits (no cost)
    } else if (name == "desktop") {  // a desktop GPU: the window's resolution, 16x anisotropic, 4x MSAA
        s.scale = 0, s.anisotropy = 16, s.msaa = 4, s.vsync = true;
        s.true_color = true;
    } else {
        return false;
    }
    return true;
}

void apply_preset(Settings& s, Preset preset) {
    const bool low_end = preset == Preset::low_end, vsync = s.vsync;
    read_legacy_preset(s, low_end ? "low-end" : "desktop");
    s.vsync = vsync;  // (not the picture's: "Least delay" was undone by it without a word)
    if (preset == Preset::balanced) s.scale = 2, s.anisotropy = 4, s.msaa = 2;
    s.fsr3 = Fsr3::off;
    s.aspect_w = low_end ? 4 : 0, s.aspect_h = low_end ? 3 : 0;
    s.frame_rate = low_end ? FrameRate::original : FrameRate::display;
}

void least_delay(Settings& s) {
    // (The frame rate stays. Measured, docs/runtime.md: a press shows after 30 ms both with a picture for each refresh
    // of a 120 Hz display and in the game's own mode, whose frames no longer wait for the retrace.)
    s.fsr3_frame_generation = false;     // (likewise)
    s.vsync = false;
    s.low_latency = true;                // (for when vsync is put back)
}

void copy_buttons(Settings& s, unsigned from, unsigned to) {
    if (from == to || from >= kPlayers || to >= kPlayers) return;
    for (unsigned c = 0; c < kControlCount; ++c) {
        std::vector<Binding>& list = s.players[to].controls[c];
        std::erase_if(list, [](const Binding& b) { return b.kind == Binding::kPad; });
        for (const Binding& b : s.players[from].controls[c])
            if (b.kind == Binding::kPad) list.push_back(b);
    }
    s.players[to].dpad_steers = s.players[from].dpad_steers;
}

void picture_defaults(Settings& s) {
    const Settings d = default_settings();
    s.aspect_w = d.aspect_w, s.aspect_h = d.aspect_h;
    s.hud = d.hud, s.hud_placement = d.hud_placement, s.hud_inset_x = d.hud_inset_x, s.hud_inset_y = d.hud_inset_y;
    s.hud_size = d.hud_size, s.hud_hidden = d.hud_hidden, s.soft_bars = d.soft_bars;
    s.speedometer = d.speedometer, s.show_inputs = d.show_inputs, s.camera_view = d.camera_view, s.whole_karts = d.whole_karts;
    s.scaling = d.scaling, s.smooth = d.smooth, s.smaa = d.smaa, s.fsr = d.fsr, s.sharpness = d.sharpness;
    s.look = d.look, s.scanlines = d.scanlines, s.mask = d.mask;
    s.brightness = d.brightness, s.contrast = d.contrast, s.gamma = d.gamma, s.saturation = d.saturation;
    s.colour_aid = d.colour_aid, s.colour_aid_strength = d.colour_aid_strength;
    s.scale = d.scale, s.anisotropy = d.anisotropy, s.msaa = d.msaa, s.fsr3 = d.fsr3, s.fsr3_frame_generation = d.fsr3_frame_generation;
    s.draw_distance = d.draw_distance, s.lod_bias = d.lod_bias, s.true_color = d.true_color, s.low_end_gpu = d.low_end_gpu, s.keep_speed = d.keep_speed;
    s.vsync = d.vsync, s.low_latency = d.low_latency, s.frame_rate = d.frame_rate, s.frame_rate_hz = d.frame_rate_hz;
}

// (By the fields themselves: a display without them builds, and the menu leaves the controls out.)
template <class P>
constexpr bool kHasColours = requires(P p) { p.brightness, p.contrast, p.gamma, p.saturation, p.colour_aid, p.colour_aid_strength; };
template <class P>
static void give_colours(P& p, const Settings& s) {
    if constexpr (kHasColours<P>) {
        p.brightness = static_cast<decltype(p.brightness)>(s.brightness), p.contrast = static_cast<decltype(p.contrast)>(s.contrast);
        p.gamma = static_cast<decltype(p.gamma)>(s.gamma), p.saturation = static_cast<decltype(p.saturation)>(s.saturation);
        p.colour_aid = static_cast<decltype(p.colour_aid)>(s.colour_aid);
        p.colour_aid_strength = static_cast<decltype(p.colour_aid_strength)>(s.colour_aid_strength);
    } else {
        (void)p, (void)s;
    }
}
bool picture_has_colours() { return kHasColours<host::Picture>; }

host::Picture picture_of(const Settings& s) {
    host::Picture p;
    p.scaling = s.scaling;
    p.smooth = s.smooth;
    p.smaa = s.smaa;
    p.soft_bars = s.soft_bars;
    p.fsr = s.fsr;
    p.sharpness = float(s.sharpness) / 100.0f;
    p.look = s.look;
    p.scanlines = float(s.scanlines) / 100.0f;
    p.mask = float(s.mask) / 100.0f;
    p.vsync = s.vsync;
    p.low_latency = s.low_latency;
    p.match_refresh = s.match_refresh;
    p.variable_refresh = s.variable_refresh;
    give_colours(p, s);
    return p;
}

float aspect_ratio(const Settings& s, float screen) {
    constexpr float original = 4.0f / 3.0f;
    if (s.aspect_w == 0 || s.aspect_h == 0) return screen > original ? (screen < 4.0f ? screen : 4.0f) : original;
    return float(s.aspect_w) / float(s.aspect_h);
}

void hud_insets(const Settings& s, float& across, float& down) {
    const bool custom = s.hud_placement == HudPlacement::custom;
    across = custom ? float(std::min(s.hud_inset_x, kHudInsetMost)) / 100.0f : 0.0f;
    down = custom ? float(std::min(s.hud_inset_y, kHudInsetMost)) / 100.0f : 0.0f;
}

unsigned render_scale(const Settings& s, int height_pixels) {
    if (s.scale) return s.scale < 8 ? s.scale : 8;
#if defined(QILIN_ANDROID)
    // The phone's display resolution says little about what its GPU can render at 60 Hz.
    (void)height_pixels;
    return 1;
#else
    if (height_pixels <= 0) return 3;
    const int k = height_pixels / 480 + (height_pixels % 480 != 0);
    return unsigned(k < 1 ? 1 : k > 8 ? 8 : k);
#endif
}

float fsr3_ratio(Fsr3 mode) {
    switch (mode) {
        case Fsr3::off: return 0.0f;
        case Fsr3::native: return 1.0f;
        case Fsr3::quality: return 1.5f;
        case Fsr3::balanced: return 1.7f;
        case Fsr3::performance: return 2.0f;
    }
    return 0.0f;
}

unsigned fsr3_min_scale(Fsr3 mode) { return mode == Fsr3::off ? 1u : unsigned(std::ceil(2.0f * fsr3_ratio(mode) - 0.001f)); }

Fsr3 fsr3_in_effect(const Settings& s, unsigned scale, bool refused) { return !refused && scale >= fsr3_min_scale(s.fsr3) ? s.fsr3 : Fsr3::off; }

namespace {

// A file saved as UTF-16 with its byte-order mark (Notepad's "Unicode" and "Unicode big endian",
// PowerShell 5's Out-File) as UTF-8; anything else as it is. Read as bytes, every line of such a
// file had a NUL in it and went back to its default. Mark an incomplete UTF-16
// unit with a NUL so it cannot turn into part of a valid setting value.
std::string utf8_from_utf16(const std::string& text) {
    if (text.size() < 2) return text;
    const auto b0 = static_cast<unsigned char>(text[0]), b1 = static_cast<unsigned char>(text[1]);
    const bool le = b0 == 0xFF && b1 == 0xFE, be = b0 == 0xFE && b1 == 0xFF;
    if (!le && !be) return text;
    std::string out;
    out.reserve(text.size());
    const auto put = [&](uint32_t cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | cp >> 6), out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | cp >> 12), out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)), out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | cp >> 18), out += static_cast<char>(0x80 | (cp >> 12 & 0x3F));
            out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)), out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    };
    const auto unit = [&](size_t at) {
        const auto lo = static_cast<unsigned char>(text[at + (le ? 0 : 1)]), hi = static_cast<unsigned char>(text[at + (le ? 1 : 0)]);
        return static_cast<uint32_t>(hi << 8 | lo);
    };
    size_t at = 2;
    for (; at + 1 < text.size(); at += 2) {
        const uint32_t u = unit(at);
        if (u >= 0xD800 && u < 0xDC00 && at + 3 < text.size()) {
            if (const uint32_t next = unit(at + 2); next >= 0xDC00 && next < 0xE000) {
                put(0x10000 + ((u - 0xD800) << 10) + (next - 0xDC00));
                at += 2;
                continue;
            }
        }
        put(u >= 0xD800 && u < 0xE000 ? 0 : u);
    }
    if (at < text.size()) put(0);
    return out;
}

// Every line; a bad one stops it, or with keep_going is said and skipped (the rest still read).
bool parse_lines(const std::string& raw, Settings& out, std::vector<std::string>& errors, bool keep_going) {
    Settings s = default_settings();
    // Lines end with LF, CRLF, or CR alone (an editor's old Mac endings): with CR alone the whole
    // file was one line, its first error stopping it and every setting at its default.
    std::string text;
    text.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i)
        if (raw[i] != '\r') text += raw[i];
        else if (i + 1 >= raw.size() || raw[i + 1] != '\n') text += '\n';
    std::istringstream in(text);
    std::string line, section;
    std::set<std::string> seen;
    for (int n = 1; std::getline(in, line); ++n) {
        if (errors.size() >= 1000) break;  // (something else than a settings file: a megabyte of it took seconds of the start)
        if (section == "?" && !trim(line).starts_with('[')) continue;
        auto new_key = seen.end();
      const auto one = [&]() -> bool {
        const auto fail = [&](const std::string& why) {
            errors.push_back("line " + std::to_string(n) + ": " + why);
            return false;
        };
        if (line.find('\0') != std::string::npos) return fail("a setting contains a NUL character or malformed UTF-16");
        if (n == 1 && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
        // A # starts a comment, except inside a value written in double quotes (a display or a
        // sound device can be called "Speakers #2"); there, "" is a quote.
        std::string value;
        if (const size_t hash = line.find('#'), eq = line.find('='); eq != std::string::npos && (hash == std::string::npos || eq < hash)) {
            const std::string rest = trim(line.substr(eq + 1));
            if (!rest.empty() && rest.front() == '"') {
                size_t at = 1;
                for (;; ++at) {
                    if (at >= rest.size()) return fail("a value that opens with a quote needs its closing quote");
                    if (rest[at] != '"') value += rest[at];
                    else if (at + 1 < rest.size() && rest[at + 1] == '"') value += '"', ++at;
                    else break;
                }
                const std::string after = trim(rest.substr(at + 1));
                if (!after.empty() && after.front() != '#') return fail("unexpected text after the closing quote");
            } else {
                value = trim(rest.substr(0, rest.find('#')));
            }
            line.erase(eq + 1);
        } else if (hash != std::string::npos) {
            line.erase(hash);
        }
        line = trim(line);
        if (line.empty()) return true;
        if (line.front() == '[') {
            if (line.back() != ']') return fail("a section is written [name]");
            section = lower(trim(line.substr(1, line.size() - 2)));
            if (section != "display" && section != "sound" && section != "controls" && section != "console" && section != "network" &&
                !(section.size() == 7 && section.starts_with("player") && section[6] >= '1' && section[6] <= '4'))
                return fail("there's no section [" + section + "] (display, sound, controls, player1 to player4, console, network)");
            return true;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) return fail("expected name = value");
        const std::string name = lower(trim(line.substr(0, eq)));
        if (section.empty()) return fail("'" + name + "' comes before any [section]");
        const auto [key, inserted] = seen.insert(section + "." + name);
        if (!inserted) return fail("'" + name + "' is set twice");
        new_key = key;
        const std::string v = lower(value);
        bool ok = true;
        const auto boolean = [&](bool& to) {
            if (v == "true") to = true;
            else if (v == "false") to = false;
            else ok = false;
            return ok ? true : fail(name + " is true or false");
        };
        // A whole number; `unit`, if given, may follow it, as the menu and the README write it
        // ("volume = 80%", "anisotropy = 16x", "latency = 40 ms"), so a value copied from there reads.
        const auto number = [&](unsigned& to, unsigned lo, unsigned hi, const char* unit = nullptr) {
            std::string digits = v;
            if (unit && digits.ends_with(unit)) digits = trim(digits.substr(0, digits.size() - std::char_traits<char>::length(unit)));
            unsigned x = 0;
            if (!decimal_digits(digits, 4, x) || x < lo || x > hi)
                return fail(name + " is a whole number from " + std::to_string(lo) + " to " + std::to_string(hi));
            to = x;
            return true;
        };
        // One of `names` (in the enumeration's order): its index.
        const auto choice = [&](std::span<const char* const> names, unsigned& to) {
            std::string list;
            for (size_t i = 0; i < names.size(); ++i) {
                if (v == names[i]) {
                    to = unsigned(i);
                    return true;
                }
                list += (i == 0 ? "" : i + 1 == names.size() ? " or " : ", ") + std::string(names[i]);
            }
            return fail(name + " is " + list);
        };
        if (section == "display") {
            unsigned pick = 0;
            if (name == "preset") {
                if (!read_legacy_preset(s, v)) return fail("the presets are original, low-end and desktop");
            } else if (name == "fullscreen") {
                if (!boolean(s.fullscreen)) return false;
            } else if (name == "monitor") {
                s.monitor = value;
            } else if (name == "aspect") {
                if (v == "auto") {
                    s.aspect_w = s.aspect_h = 0;
                } else {
                    // W:H, whole numbers of up to four digits; from 4:3 (the game's own) to 4:1.
                    const size_t colon = v.find(':');
                    unsigned w = 0, h = 0;
                    bool good = colon != std::string::npos && colon >= 1 && colon <= 4 && v.size() >= colon + 2 && v.size() <= colon + 5;
                    for (size_t i = 0; good && i < v.size(); ++i) {
                        if (i == colon) continue;
                        good = settings_digit(v[i]);
                        unsigned& part = i < colon ? w : h;
                        if (good) part = part * 10 + unsigned(v[i] - '0');
                    }
                    if (!good || w == 0 || h == 0 || w * 3 < h * 4 || w > h * 4)
                        return fail("aspect is auto or width:height, from 4:3 to 4:1 (16:10, 16:9, 21:9, 32:9)");
                    s.aspect_w = w, s.aspect_h = h;
                }
            } else if (name == "hud") {
                if (!choice(kHuds, pick)) return false;
                s.hud = Hud(pick);
            } else if (name == "hud_placement") {
                if (!choice(kHudPlacements, pick)) return false;
                s.hud_placement = HudPlacement(pick);
            } else if (name == "hud_inset_x") {
                if (!number(s.hud_inset_x, 0, kHudInsetMost, "%")) return false;
            } else if (name == "hud_inset_y") {
                if (!number(s.hud_inset_y, 0, kHudInsetMost, "%")) return false;
            } else if (name == "hud_size") {
                if (!number(s.hud_size, kHudSizeLeast, 100, "%")) return false;
            } else if (name == "hud_hidden") {
                if (!boolean(s.hud_hidden)) return false;
            } else if (name == "speedometer") {
                if (!choice(kSpeedometers, pick)) return false;
                s.speedometer = Speedometer(pick);
            } else if (name == "show_inputs") {
                if (!boolean(s.show_inputs)) return false;
            } else if (name == "camera_view") {
                if (!number(s.camera_view, kCameraViewLeast, kCameraViewMost, "%")) return false;
            } else if (name == "whole_karts") {
                if (!boolean(s.whole_karts)) return false;
            } else if (name == "soft_bars") {
                if (!boolean(s.soft_bars)) return false;
            } else if (name == "scaling") {
                if (v == "integer") s.scaling = host::Scaling::integer;
                else if (v == "fit") s.scaling = host::Scaling::fit;
                else if (v == "stretch") s.scaling = host::Scaling::stretch;
                else return fail("scaling is integer, fit or stretch");
            } else if (name == "smooth") {
                if (!boolean(s.smooth)) return false;
            } else if (name == "smaa") {
                if (!boolean(s.smaa)) return false;
            } else if (name == "fsr") {
                if (!boolean(s.fsr)) return false;
            } else if (name == "sharpness") {
                if (!number(s.sharpness, 0, 100, "%")) return false;
            } else if (name == "fsr3") {
                if (!choice(kFsr3Modes, pick)) return false;
                s.fsr3 = Fsr3(pick);
            } else if (name == "fsr3_frame_generation") {
                if (!boolean(s.fsr3_frame_generation)) return false;
            } else if (name == "look") {
                if (v == "plain") s.look = host::Look::plain;
                else if (v == "crt") s.look = host::Look::crt;
                else return fail("look is plain or crt");
            } else if (name == "scanlines") {
                if (!number(s.scanlines, 0, 100, "%")) return false;
            } else if (name == "mask") {
                if (!number(s.mask, 0, 100, "%")) return false;
            } else if (name == "brightness") {
                if (!number(s.brightness, 50, 150, "%")) return false;
            } else if (name == "contrast") {
                if (!number(s.contrast, 50, 150, "%")) return false;
            } else if (name == "gamma") {
                if (!number(s.gamma, 50, 200, "%")) return false;
            } else if (name == "saturation") {
                if (!number(s.saturation, 0, 200, "%")) return false;
            } else if (name == "colour_aid") {
                if (!choice(kColourAids, s.colour_aid)) return false;
            } else if (name == "colour_aid_strength") {
                if (!number(s.colour_aid_strength, 0, 100, "%")) return false;
            } else if (name == "render_resolution") {
                // (Said here, not by number(): the message names auto, the default this file is written with.)
                // ("4x", as the menu shows it, reads as 4.)
                const std::string given = v.size() > 1 && v.back() == 'x' ? trim(v.substr(0, v.size() - 1)) : v;
                unsigned scale = 0;
                if (v == "auto" || (!given.empty() && given.find_first_not_of('0') == std::string::npos)) s.scale = 0;
                else if (decimal_digits(given, 4, scale) && scale >= 1 && scale <= 8) s.scale = scale;
                else return fail("render_resolution is auto or a whole number from 1 to 8");
            } else if (name == "anisotropy") {
                unsigned a = 0;
                if (!number(a, 1, 16, "x")) return false;
                if (a & (a - 1)) return fail("anisotropy is 1, 2, 4, 8 or 16");
                s.anisotropy = a;
            } else if (name == "msaa") {
                const std::string given = v.size() > 1 && v.back() == 'x' ? trim(v.substr(0, v.size() - 1)) : v;  // ("4x", as the menu shows it)
                if (given == "off" || given == "1") s.msaa = 1;
                else if (given == "2" || given == "4" || given == "8") s.msaa = unsigned(given[0] - '0');
                else return fail("msaa is off, 2, 4 or 8");
            } else if (name == "draw_distance") {
                unsigned distance = 0;
                if (!number(distance, 1, 16, "x")) return false;
                if (distance & (distance - 1)) return fail("draw_distance is 1, 2, 4, 8 or 16");
                s.draw_distance = distance;
            } else if (name == "low_end_gpu") {
                if (!choice(kLowEndGpu, pick)) return false;
                s.low_end_gpu = LowEndGpu(pick);
            } else if (name == "keep_speed") {
                if (!boolean(s.keep_speed)) return false;
            } else if (name == "performance_overlay_short") {
                if (!boolean(s.overlay_short)) return false;
            } else if (name == "texture_lod_bias") {
                // A decimal in quarters, -2 to +2: "-0.5", "1", "0.25".
                int q = 0;
                if (!lod_quarters(v, q) || q < -8 || q > 8) return fail("texture_lod_bias is -2 to 2, in quarters (-0.5, 0, 0.25, 1)");
                s.lod_bias = q;
            } else if (name == "true_color") {
                if (!boolean(s.true_color)) return false;
            } else if (name == "vsync") {
                if (!boolean(s.vsync)) return false;
            } else if (name == "frame_rate") {
                // (Earlier versions offered "60", which was the same as original for this game.)
                unsigned hz = 0;
                if (v == "60") {
                    s.frame_rate = FrameRate::original;
                } else if (decimal_digits(v, 4, hz) && hz >= kFrameRateLeast && hz <= kFrameRateMost) {
                    s.frame_rate = FrameRate::custom, s.frame_rate_hz = hz;
                } else {
                    pick = unsigned(std::size(kFrameRates));
                    for (unsigned i = 0; i < std::size(kFrameRates); ++i)
                        if (v == kFrameRates[i]) pick = i;
                    if (pick == std::size(kFrameRates))
                        return fail("frame_rate is original, display, unlimited or a whole number from " + std::to_string(kFrameRateLeast) + " to " +
                                    std::to_string(kFrameRateMost));
                    s.frame_rate = FrameRate(pick);
                }
            } else if (name == "menu_scale") {
                if (!number(s.menu_scale, kMenuScaleLeast, kMenuScaleMost, "%")) return false;
            } else if (name == "menu_language") {
                const std::string wanted = lower(value);
                if (wanted != "auto" && std::find(std::begin(kMenuLanguages), std::end(kMenuLanguages), wanted) == std::end(kMenuLanguages))
                    return fail("menu_language is auto, en, de, fr, es, it, nl or pt");
                s.menu_language = wanted;
            } else if (name == "low_latency") {
                if (!boolean(s.low_latency)) return false;
            } else if (name == "gpu") {
                s.gpu = value;
            } else if (name == "performance_overlay") {
                if (!boolean(s.performance_overlay)) return false;
            } else if (name == "match_refresh") {
                if (!boolean(s.match_refresh)) return false;
            } else if (name == "variable_refresh") {
                if (!boolean(s.variable_refresh)) return false;
            } else if (name == "texture_dump") {
                if (!boolean(s.texture_dump)) return false;
            } else if (name == "texture_load") {
                if (!boolean(s.texture_load)) return false;
            } else if (name == "window_width" || name == "window_height") {
                unsigned& to = name == "window_width" ? s.window_width : s.window_height;
                unsigned x = 0;
                if (v != "0" && !number(x, name == "window_width" ? 320 : 240, 9999)) return false;
                to = x;
            } else if (name == "window_x" || name == "window_y") {
                int& to = name == "window_x" ? s.window_x : s.window_y;
                if (v == "center") {
                    to = kWindowCentered;
                } else {
                    // A whole number, maybe negative (a display left of or above the main one).
                    const bool negative = !v.empty() && v.front() == '-';
                    const std::string digits = negative ? v.substr(1) : v;
                    unsigned x = 0;
                    if (!decimal_digits(digits, 5, x) || x > 32767) return fail(name + " is center or a whole number from -32767 to 32767");
                    to = negative ? -int(x) : int(x);
                }
            } else if (name == "window_maximized") {
                if (!boolean(s.window_maximized)) return false;
            } else if (name == "pause_unfocused") {
                if (!boolean(s.pause_unfocused)) return false;
            } else if (name == "pause_asleep") {
                if (!boolean(s.pause_asleep)) return false;
            } else {
                return fail("[display] has no '" + name +
                            "' (fullscreen monitor aspect hud hud_placement hud_inset_x hud_inset_y hud_size hud_hidden speedometer show_inputs camera_view whole_karts soft_bars scaling smooth smaa fsr sharpness fsr3 "
                            "fsr3_frame_generation look scanlines mask brightness contrast gamma saturation colour_aid colour_aid_strength "
                            "render_resolution anisotropy msaa draw_distance low_end_gpu keep_speed texture_lod_bias true_color vsync low_latency frame_rate gpu performance_overlay performance_overlay_short menu_scale menu_language "
                            "match_refresh variable_refresh texture_dump texture_load window_width window_height window_x window_y "
                            "window_maximized pause_unfocused pause_asleep)");
            }
            return true;
        }
        if (section == "sound") {
            unsigned pick = 0;
            if (name == "volume") {
                if (!number(s.volume, 0, 100, "%")) return false;
            } else if (name == "music_volume") {
                if (!number(s.music_volume, 0, 100, "%")) return false;
            } else if (name == "effects_volume") {
                if (!number(s.effects_volume, 0, 100, "%")) return false;
            } else if (name == "voices_volume") {
                if (!number(s.voices_volume, 0, 100, "%")) return false;
            } else if (name == "muted") {
                if (!boolean(s.muted)) return false;
            } else if (name == "mono") {
                if (!boolean(s.mono)) return false;
            } else if (name == "night") {
                if (!boolean(s.night)) return false;
            } else if (name == "balance") {
                const bool negative = !value.empty() && value.front() == '-';
                const std::string digits = negative ? value.substr(1) : value;
                unsigned x = 0;
                if (!decimal_digits(digits, 3, x) || x > 100) return fail("balance is a whole number from -100 (left only) to 100 (right only)");
                s.balance = negative ? -int(x) : int(x);
            } else if (name == "mute_unfocused") {
                if (!boolean(s.mute_unfocused)) return false;
            } else if (name == "output") {
                if (!choice(kOutputs, pick)) return false;
                s.sound_output = host::SoundOutput(pick);
            } else if (name == "device") {
                s.sound_device = value;
            } else if (name == "latency") {
                if (!number(s.sound_latency_ms, host::AudioOut::kLeastLatencyMs, host::AudioOut::kMostLatencyMs, "ms")) return false;
            } else {
                return fail("[sound] has no '" + name + "' (volume music_volume effects_volume voices_volume muted mute_unfocused mono balance night output device latency)");
            }
            return true;
        }
        if (section == "console") {
            if (name == "language") {
                // SRAM's codes (OS_LANG_*). Dutch (5) is a GameCube language too, but no release of this game has it.
                static constexpr const char* kLanguages[] = {"english", "german", "french", "spanish", "italian"};
                unsigned code = 0;
                while (code < 5 && v != kLanguages[code]) ++code;
                if (code == 5) return fail("language is english, german, french, spanish or italian (the European disc's; the USA disc has english only)");
                s.language = code;
            } else if (name == "sound") {
                if (v == "mono") s.sound = 0;
                else if (v == "stereo") s.sound = 1;
                else return fail("sound is mono or stereo");
            } else if (name == "progressive") {
                if (!boolean(s.progressive)) return false;
            } else if (name == "component_cable") {
                if (!boolean(s.component_cable)) return false;
            } else if (name == "pal60") {
                if (!boolean(s.eu_rgb60)) return false;
            } else if (name == "skip_opening") {
                if (!boolean(s.skip_opening)) return false;
            } else if (name == "lap_times") {
                if (!boolean(s.lap_times)) return false;
            } else if (name == "mods") {
                if (!boolean(s.mods)) return false;
            } else if (name == "disc_speed") {
                if (v == "console" || v == "1x" || v == "1") s.disc_speed = 1;
                else if (v == "2x" || v == "2") s.disc_speed = 2;
                else if (v == "4x" || v == "4") s.disc_speed = 4;
                else if (v == "8x" || v == "8") s.disc_speed = 8;
                else if (v == "instant" || v == "0") s.disc_speed = 0;
                else return fail("disc_speed is console, 2x, 4x, 8x or instant");
            } else {
                return fail("[console] has no '" + name + "' (language sound progressive component_cable pal60 skip_opening lap_times mods disc_speed)");
            }
            return true;
        }
        if (section == "network") {
            if (name == "lan") {
                if (!boolean(s.lan)) return false;
            } else if (name == "port") {  // (five digits: number() takes four)
                unsigned port = 0;
                if (!decimal_digits(v, 5, port) || port < 1024 || port > 65535) return fail("port is a whole number from 1024 to 65535");
                s.lan_port = port;
            } else if (name == "multicast") {
                if (!boolean(s.lan_multicast)) return false;
            } else if (name == "peers") {
                std::vector<std::string> peers;
                std::string why;
                if (!lan::parse_peers(value, peers, why)) return fail(why);
                s.lan_peers = value;
            } else {
                return fail("[network] has no '" + name + "' (lan port multicast peers)");
            }
            return true;
        }
        if (section == "controls") {
            if (name == "stick_deadzone") {
                if (!number(s.stick_deadzone, 0, 50, "%")) return false;
            } else if (name == "stick_threshold") {
                if (!number(s.stick_threshold, 5, 95, "%")) return false;
            } else if (name == "trigger_threshold") {
                if (!number(s.trigger_threshold, 5, 95, "%")) return false;
            } else if (name == "rumble_strength") {
                if (!number(s.rumble_strength, 0, 100, "%")) return false;
            } else if (name == "stick_range") {
                if (!number(s.stick_range, kStickRangeLeast, 100, "%")) return false;
            } else if (name == "stick_curve") {
                if (!number(s.stick_curve, 0, 100, "%")) return false;
            } else if (name == "key_ramp") {
                if (!number(s.key_ramp_ms, 0, kKeyRampMost, "ms")) return false;
            } else if (name == "tilt_full") {
                if (!number(s.tilt_full, kTiltLeast, kTiltMost, "degrees")) return false;
            } else if (const auto* const hot = std::find(std::begin(kHotkeyNames), std::end(kHotkeyNames), name); hot != std::end(kHotkeyNames)) {
                std::string why;
                if (!parse_bindings(value, s.hotkeys[hot - kHotkeyNames], why)) return fail(why);
            } else if (name == "phone_rumble") {
                if (!boolean(s.phone_rumble)) return false;
            } else if (name == "reset") {
                std::string why;
                if (!parse_bindings(value, s.reset, why)) return fail(why);
            } else if (name == "mute") {
                std::string why;
                if (!parse_bindings(value, s.mute, why)) return fail(why);
            } else if (name == "pause_on_disconnect") {
                if (!boolean(s.pause_on_disconnect)) return false;
            } else if (name == "touch") {
                const std::string when = lower(value);
                if (when != "auto" && when != "on" && when != "off") return fail("touch is auto, on or off");
                s.touch = when == "on" ? TouchControls::on : when == "off" ? TouchControls::off : TouchControls::automatic;
            } else if (name == "touch_size") {
                if (!number(s.touch_size, kTouchSizeLeast, kTouchSizeMost, "%")) return false;
            } else if (name == "touch_opacity") {
                if (!number(s.touch_opacity, 20, 100, "%")) return false;
            } else if (name == "touch_places") {
                if (!TouchLayout::good_places(value)) return fail("touch_places is name=across,down; for each control moved, from 0 to 1");
                s.touch_places = value;
            } else {
                return fail("[controls] has no '" + name +
                            "' (stick_deadzone stick_range stick_curve key_ramp tilt_full stick_threshold trigger_threshold rumble_strength phone_rumble reset mute open_menu screenshot frame_times volume_down volume_up original_picture hud pause_on_disconnect touch touch_size touch_opacity touch_places; a player's controls are in "
                            "[player1] to [player4])");
            }
            return true;
        }
        // [player1] to [player4]
        Player& p = s.players[section[6] - '1'];
        if (name == "controller") {
            p.controller = v == "none" ? "none" : value;
            return true;
        }
        if (name == "rumble") {
            if (!boolean(p.rumble)) return false;
            return true;
        }
        if (name == "rumble_strength") return number(p.rumble_strength, 0, 100, "%");
        if (name == "more_dead_zone") return number(p.more_dead_zone, 0, 40, "%");
        if (name == "device") {
            if (v == "controller") p.wheel = false;
            else if (v == "wheel") p.wheel = true;
            else return fail("device is controller or wheel");
            return true;
        }
        if (name == "dpad_steers") return boolean(p.dpad_steers);
        if (name == "accelerates") return boolean(p.accelerates);
        if (name == "tilt_steers") return boolean(p.tilt_steers);
        unsigned c = 0;
        while (c < kControlCount && name != kControlNames[c]) ++c;
        if (c == kControlCount)
            return fail("'" + name + "' isn't one of a GameCube controller's controls (a b x y z l r start up down left right "
                        "stick_up stick_down stick_left stick_right c_up c_down c_left c_right stick_half), controller, rumble, rumble_strength, more_dead_zone, device, dpad_steers, accelerates or tilt_steers");
        std::string why;
        if (!parse_bindings(value, p.controls[c], why)) return fail(why);
        return true;
      };
        if (!one()) {
            if (!keep_going) return false;
            if (new_key != seen.end()) seen.erase(new_key);  // a failed value does not block a valid later line
            // (A section that isn't one: what follows it belongs to none, until the next.)
            if (trim(line).starts_with('[')) section = "?";
        }
    }
    for (unsigned a = 0; a < kPlayers; ++a)
        for (unsigned b = a + 1; b < kPlayers; ++b)
            if (!s.players[a].controller.empty() && s.players[a].controller != "none" &&
                s.players[a].controller == s.players[b].controller) {
                errors.push_back("players " + std::to_string(a + 1) + " and " + std::to_string(b + 1) +
                                 " cannot use the same explicit controller");
                if (!keep_going) return false;
                s.players[b].controller.clear();  // (the later one: automatic)
            }
    out = std::move(s);
    return errors.empty();
}

}  // namespace

bool parse_settings(const std::string& text, Settings& out, std::string& error) {
    std::vector<std::string> errors;
    Settings s;
    if (!parse_lines(utf8_from_utf16(text), s, errors, false)) {
        error = errors.empty() ? std::string("unreadable") : errors.front();
        return false;
    }
    error.clear();
    out = std::move(s);
    return true;
}

Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors) {
    errors.clear();
    Settings s;
    parse_lines(utf8_from_utf16(text), s, errors, true);
    return s;
}

constexpr const char* kLanguageNames[] = {"english", "german", "french", "spanish", "italian"};  // SRAM's codes 0-4

std::string settings_text(const Settings& s) {
    if (s.enhanced_display) {
        Settings saved = s;
        set_original_display(saved, false);
        return settings_text(saved);
    }
    const auto b = [](bool v) { return v ? "true" : "false"; };
    // A value as the file holds it: in quotes where it has a # (else a comment), opens with a
    // quote, or begins or ends with white space (a tab too), which reading would trim. A line
    // break can't be kept in a line: a name with one (from a driver) is written with spaces.
    const auto q = [](std::string v) {
        std::replace_if(v.begin(), v.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
        if (v.find('#') == std::string::npos && (v.empty() || (v.front() != '"' && !settings_space(v.front()) && !settings_space(v.back())))) return v;
        std::string out = "\"";
        for (char ch : v) out += ch == '"' ? std::string("\"\"") : std::string(1, ch);
        return out + "\"";
    };
    std::string t =
        "# Mario Kart: Double Dash!! QilinRecomp settings. The settings menu (F1 or Esc in the game) changes these and saves\n"
        "# them here; any text editor works too. Delete the file to get the defaults back.\n"
        "# Each line is name = value; # starts a comment. A value with a # in it is written in double\n"
        "# quotes (device = \"Speakers #2\"), and a quote inside those twice.\n"
        "\n"
        "[display]\n"
        "# Borderless full screen (F11 or Alt+Enter switch it), and on which display (its name; empty: the main one).\n"
        "fullscreen = " + std::string(b(s.fullscreen)) + "\n"
        "monitor = " + q(s.monitor) + "\n"
        "# The picture's shape, width:height: 4:3 is the original; a wider one (16:10, 16:9, 21:9, 32:9, any up to\n"
        "# 4:1) shows more at the sides; auto is the screen's own. hud: where the game's HUD goes on a wider\n"
        "# picture: edges, middle (the middle 4:3) or stretched. Menus and movies stay 4:3.\n"
        "aspect = " + (s.aspect_w && s.aspect_h ? std::to_string(s.aspect_w) + ":" + std::to_string(s.aspect_h) : std::string("auto")) + "\n"
        "hud = " + kHuds[unsigned(s.hud)] + "\n"
        "# Where the HUD sits in play: original (where the game puts it) or custom, its parts at the sides moved in\n"
        "# from the screen's edges by hud_inset_x percent of the picture's width, and those also at the top or bottom\n"
        "# by hud_inset_y percent of its height (0 to 25 each); what is in the middle stays.\n"
        "hud_placement = " + kHudPlacements[unsigned(s.hud_placement)] + "\n"
        "hud_inset_x = " + std::to_string(s.hud_inset_x) + "\n"
        "hud_inset_y = " + std::to_string(s.hud_inset_y) + "\n"
        "# hud_size: those parts at the sides smaller, 50 to 100 percent, each at its own edge; hud_hidden: not drawn\n"
        "# at all while a race is driven (paused, and after the finish, they are there).\n"
        "hud_size = " + std::to_string(s.hud_size) + "\n"
        "hud_hidden = " + b(s.hud_hidden) + "\n"
        "# speedometer: each player's speed at the lower edge of their picture while driving: off, kmh or mph;\n"
        "# show_inputs: what they press, beside it. camera_view: how much a race's cameras take in, 80 to 150 percent.\n"
        "speedometer = " + kSpeedometers[unsigned(s.speedometer)] + "\n"
        "show_inputs = " + b(s.show_inputs) + "\n"
        "camera_view = " + std::to_string(s.camera_view) + "\n"
        "# whole_karts: every kart and its drivers in full detail however far off; the game draws the far ones plainer.\n"
        "whole_karts = " + b(s.whole_karts) + "\n"
        "# soft_bars: where the picture doesn't fill the window, itself out of focus and dark in place of black bars.\n"
        "soft_bars = " + b(s.soft_bars) + "\n"
        "# The picture's size: integer (whole multiples of the console's, the sharpest), fit (the largest that\n"
        "# keeps its shape) or stretch (the whole window). smooth: filtered; false: nearest pixel.\n"
        "scaling = " + scaling_name(s.scaling) + "\n"
        "smooth = " + b(s.smooth) + "\n"
        "# smaa: SMAA anti-aliasing (smooths jagged edges). fsr: AMD FSR 1 upscaling where the picture is shown\n"
        "# larger than it's drawn (not at whole multiples), with its sharpening, 0 to 100.\n"
        "smaa = " + b(s.smaa) + "\n"
        "fsr = " + b(s.fsr) + "\n"
        "sharpness = " + std::to_string(s.sharpness) + "\n"
        "# AMD FSR 3 on the 3D scene, before the effects and the HUD: off; native (temporal anti-aliasing at the\n"
        "# render resolution); quality, balanced or performance (the scene drawn 1.5, 1.7 or 2 times smaller and\n"
        "# upscaled). It needs the scene it's given at twice the console's resolution or more: render_resolution 2\n"
        "# for native, 3 for quality, 4 for balanced and performance; below that, and with frame_rate other than\n"
        "# original, msaa is used instead. Its sharpening is sharpness's. fsr3_frame_generation: a frame made\n"
        "# between each two of the game's, for a display of 120 Hz or more.\n"
        "fsr3 = " + kFsr3Modes[unsigned(s.fsr3)] + "\n"
        "fsr3_frame_generation = " + b(s.fsr3_frame_generation) + "\n"
        "# Its look: plain, or crt (a CRT television: raster lines and phosphor stripes). For crt, how dark the\n"
        "# gaps between lines are and how strong the stripes, 0 to 100.\n"
        "look = " + (s.look == host::Look::crt ? "crt" : "plain") + "\n"
        "scanlines = " + std::to_string(s.scanlines) + "\n"
        "mask = " + std::to_string(s.mask) + "\n"
        "# The picture's colours, in percent, 100 the game's own: brightness and contrast 50 to 150, gamma 50 to 200\n"
        "# (higher: lighter middle tones), saturation 0 to 200. colour_aid: off, or protan, deutan or tritan for\n"
        "# players who see reds, greens or blues weakly (what they lose is moved into colours they tell apart), at\n"
        "# colour_aid_strength, 0 to 100.\n"
        "brightness = " + std::to_string(s.brightness) + "\n"
        "contrast = " + std::to_string(s.contrast) + "\n"
        "gamma = " + std::to_string(s.gamma) + "\n"
        "saturation = " + std::to_string(s.saturation) + "\n"
        "colour_aid = " + kColourAids[std::min(s.colour_aid, 3u)] + "\n"
        "colour_aid_strength = " + std::to_string(s.colour_aid_strength) + "\n"
        "# Internal resolution as a multiple of the GameCube's 640x480: 1 to 8, or auto. Auto uses 1x on\n"
        "# Android (with half the columns of a wide picture while the GPU can't keep up; the log and the menu\n"
        "# say when) and follows the window's height elsewhere. Higher is sharper and needs a faster GPU:\n"
        "# 8x is 64 times 1x's pixels. MKDD_SCALE in the environment overrides it.\n"
        "render_resolution = " + (s.scale ? std::to_string(s.scale) : std::string("auto")) + "\n"
        "# Texture filtering at an angle: 1 (the console's), 2, 4, 8 or 16.\n"
        "anisotropy = " + std::to_string(s.anisotropy) + "\n"
        "# Multisample anti-aliasing: off (the console's), 2, 4 or 8 samples a pixel, at most what the GPU has.\n"
        "# It smooths polygons' edges, for GPU time and memory (more at a high render_resolution).\n"
        "msaa = " + (s.msaa > 1 ? std::to_string(s.msaa) : std::string("off")) + "\n"
        "# Texture LOD bias, added to each mipmapped texture's own: -2 to 2 in quarters (0, the game's; below 0,\n"
        "# sharper in the distance and maybe shimmering; above, blurrier).\n"
        "texture_lod_bias = " + lod_text(s.lod_bias) + "\n"
        "# Race draw distance multiplier: 1 (original), 2, 4, 8 or 16.\n"
        "draw_distance = " + std::to_string(s.draw_distance) + "\n"
        "# A low-end GPU: auto (on Android, a Mali-G31, G51, G52 or G57, a smaller Adreno, a PowerVR, or\n"
        "# a phone with 4 GB of memory or less; never elsewhere), on or off. It starts with half the columns of\n"
        "# a wide picture (render_resolution = auto) and without pictures between frames, and takes each back\n"
        "# when the GPU's times show room for it.\n"
        "low_end_gpu = " + kLowEndGpu[unsigned(s.low_end_gpu)] + "\n"
        "# keep_speed: where the GPU can't draw the game's 60 pictures a second, and nothing else is left to save,\n"
        "# true: some of them are left out and the game keeps its speed; false: all are drawn, and the game slows.\n"
        "keep_speed = " + b(s.keep_speed) + "\n"
        "# Colour depth: true, 24-bit colour (smooth gradients); false, the console's 18 bits with its dither\n"
        "# pattern where the game draws that way.\n"
        "true_color = " + b(s.true_color) + "\n"
        "# vsync: true, no tearing; false, the lowest latency. low_latency: with vsync, at most one frame\n"
        "# waiting for the display.\n"
        "vsync = " + b(s.vsync) + "\n"
        "low_latency = " + b(s.low_latency) + "\n"
        "# Frames a second: original (the game's own 59.94, each shown as it comes), display (pictures drawn\n"
        "# between the game's frames, one for each refresh of a faster display) or unlimited (as fast as they\n"
        "# draw, without vsync), or a number of your own, 31 to 1000 (with vsync, no more than the display's\n"
        "# refresh). All but the first show the game one frame (17 ms) later.\n"
        "# On Android they stop, for as long as needed, when the GPU can't keep up with the game itself.\n"
        "frame_rate = " + (s.frame_rate == FrameRate::custom ? std::to_string(s.frame_rate_hz) : std::string(kFrameRates[unsigned(s.frame_rate)])) + "\n"
        "# The graphics device, by name (empty: the best one).\n"
        "gpu = " + q(s.gpu) + "\n"
        "# Frame rate, 1% and 0.1% lows and recent frame times in a corner (F3 switches it).\n"
        "performance_overlay = " + b(s.performance_overlay) + "\n"
        "# Of it the frame rate alone, in one short line.\n"
        "performance_overlay_short = " + b(s.overlay_short) + "\n"
        "# The settings menu's and the frame times' size, 75 to 200 percent of the usual.\n"
        "menu_scale = " + std::to_string(s.menu_scale) + "\n"
        "# The menu's language: auto (the system's, where it is one of these), en, de, fr, es, it, nl or pt.\n"
        "menu_language = " + s.menu_language + "\n"
        "# Fullscreen on a display whose refresh isn't a multiple of 60 Hz (75, 144, 165 Hz): switch to the\n"
        "# highest refresh at the same resolution that is (120 Hz on a 144 Hz monitor), so frames are even.\n"
        "match_refresh = " + b(s.match_refresh) + "\n"
        "# A G-Sync, FreeSync or VRR display with it on in its driver: no switch and no locking to the\n"
        "# refresh; the display follows the game's own 59.94 frames a second.\n"
        "variable_refresh = " + b(s.variable_refresh) + "\n"
        "# Texture packs. texture_dump: save each texture the game draws, once, as a PNG file in textures/dump\n"
        "# in this folder (named <hash>_<format>_<width>x<height>.png). texture_load: draw each PNG file so\n"
        "# named in textures/load (or a folder inside it) in that texture's place, at any size. An empty\n"
        "# textures/load costs nothing.\n"
        "texture_dump = " + b(s.texture_dump) + "\n"
        "texture_load = " + b(s.texture_load) + "\n"
        "# The window, as last left (not in full screen): its size in pixels (0: 960x720), where it is\n"
        "# (center, or the top left corner's place on the desktop) and whether it's maximized.\n"
        "window_width = " + std::to_string(s.window_width) + "\n"
        "window_height = " + std::to_string(s.window_height) + "\n"
        "window_x = " + (s.window_x == kWindowCentered ? std::string("center") : std::to_string(s.window_x)) + "\n"
        "window_y = " + (s.window_y == kWindowCentered ? std::string("center") : std::to_string(s.window_y)) + "\n"
        "window_maximized = " + b(s.window_maximized) + "\n"
        "# Pause the game while another window has the focus (it goes on when this one has it again), and\n"
        "# open the settings menu over it when the computer has slept. Neither while LAN play is on.\n"
        "pause_unfocused = " + b(s.pause_unfocused) + "\n"
        "pause_asleep = " + b(s.pause_asleep) + "\n"
        "\n"
        "[sound]\n"
        "# Playback volume, 0 to 100, and optional muting while another window has the focus.\n"
        "volume = " + std::to_string(s.volume) + "\n"
        "# The music, the effects and the drivers' voices, each 0 to 100 percent of what the game mixes.\n"
        "music_volume = " + std::to_string(s.music_volume) + "\n"
        "effects_volume = " + std::to_string(s.effects_volume) + "\n"
        "voices_volume = " + std::to_string(s.voices_volume) + "\n"
        "mute_unfocused = " + b(s.mute_unfocused) + "\n"
        "# muted: no sound at all, the volume kept. mono: the same on both sides. balance: -100 (left only) to\n"
        "# 100 (right only). night: loud moments quieter and quiet ones louder.\n"
        "muted = " + b(s.muted) + "\n"
        "mono = " + b(s.mono) + "\n"
        "balance = " + std::to_string(s.balance) + "\n"
        "night = " + b(s.night) + "\n"
        "# output: stereo; surround (5.1 from the game's Dolby Surround signal: choose\n"
        "# Surround in the game's own sound options too); or device (surround where the device has six\n"
        "# speakers or more, else stereo). device: the playback device by its name (empty: the system's\n"
        "# default, followed when it changes).\n"
        "output = " + kOutputs[unsigned(s.sound_output)] + "\n"
        "device = " + q(s.sound_device) + "\n"
        "# latency: the sound queued ahead of the device, in milliseconds, 10 to 200.\n"
        "# Less: sound closer to the picture; too little for the PC: gaps (the log's 5-second report counts\n"
        "# them as \"ran dry\"). A device that can't be kept fed with that little gets what it needs.\n"
        "latency = " + std::to_string(s.sound_latency_ms) + "\n"
        "\n"
        "[controls]\n"
        "# stick_deadzone: how much of a stick's travel from its centre reads as the centre, 0-50 percent.\n"
        "# stick_threshold: where a stick's direction counts as pressed when it's bound to a button, 5-95.\n"
        "# trigger_threshold: where L and R click (the press at the end of the GameCube's triggers), 5-95 percent\n"
        "# of a trigger's travel. Releases are 5 points lower to resist jitter. rumble_strength: 0-100.\n"
        "# phone_rumble (Android): the phone itself rumbles while you play by touch.\n"
        "stick_deadzone = " + std::to_string(s.stick_deadzone) + "\n"
        "# stick_range: how far a stick goes until it counts as all the way, 50-100 percent of its travel (less for a\n"
        "# worn stick that doesn't get to its edge any more). stick_curve: how much gentler it is near its middle, for\n"
        "# finer steering, 0 (even) to 100; the edge stays the edge.\n"
        "stick_range = " + std::to_string(s.stick_range) + "\n"
        "stick_curve = " + std::to_string(s.stick_curve) + "\n"
        "# key_ramp: in a race, how long a key or the D-pad takes to steer all the way, in milliseconds: 0 (at once)\n"
        "# to 400; a short press then steers a little. tilt_full: the degrees a controller is tilted to steer all the\n"
        "# way, 10 to 60, for the players whose tilt_steers is true.\n"
        "key_ramp = " + std::to_string(s.key_ramp_ms) + "\n"
        "tilt_full = " + std::to_string(s.tilt_full) + "\n"
        "stick_threshold = " + std::to_string(s.stick_threshold) + "\n"
        "trigger_threshold = " + std::to_string(s.trigger_threshold) + "\n"
        "rumble_strength = " + std::to_string(s.rumble_strength) + "\n"
        "phone_rumble = " + b(s.phone_rumble) + "\n"
        "# reset: the console's reset button, held while any of these inputs is (written as a player's controls\n"
        "# are, below; a pad's input on any controller). The game's own reset follows: back to its start. None\n"
        "# by default, as a stray press loses the race or cup being played.\n"
        "reset =" + [&] {
            std::string list;
            for (size_t i = 0; i < s.reset.size(); ++i) list += (i ? ", " : "") + binding_text(s.reset[i]);
            return list.empty() ? std::string() : " " + q(list);
        }() + "\n"
        "# mute: the sound off, and on again, at each press of one of these inputs (written as reset's). None by default.\n"
        "mute =" + [&] {
            std::string list;
            for (size_t i = 0; i < s.mute.size(); ++i) list += (i ? ", " : "") + binding_text(s.mute[i]);
            return list.empty() ? std::string() : " " + q(list);
        }() + "\n"
        "# What else a key or any controller's input may do, each written as reset is and none by default: open_menu (this\n"
        "# settings menu), screenshot, frame_times (the readout on and off), volume_down and volume_up (by 10),\n"
        "# original_picture (the console's picture and back) and hud (hud_hidden on and off).\n" +
        [&] {
            std::string lines;
            for (unsigned h = 0; h < kHotkeyCount; ++h) {
                std::string list;
                for (size_t i = 0; i < s.hotkeys[h].size(); ++i) list += (i ? ", " : "") + binding_text(s.hotkeys[h][i]);
                lines += std::string(kHotkeyNames[h]) + " =" + (list.empty() ? std::string() : " " + q(list)) + "\n";
            }
            return lines;
        }() +
        "# pause_on_disconnect: open the settings menu over the paused game when a controller being played with\n"
        "# goes (its battery, a cable). Not while LAN play is on.\n"
        "pause_on_disconnect = " + b(s.pause_on_disconnect) + "\n"
        "# touch: controls drawn over the game for a touch screen, which play the first port: auto (on an iPad or iPhone\n"
        "# while no controller is connected), on or off. touch_size: 60-160 percent. touch_opacity: 20-100. touch_places:\n"
        "# those moved in the menu, each control's centre as a part of the screen. (The Android app has its own.)\n"
        "touch = " + (s.touch == TouchControls::on ? "on" : s.touch == TouchControls::off ? "off" : "auto") + "\n"
        "touch_size = " + std::to_string(s.touch_size) + "\n"
        "touch_opacity = " + std::to_string(s.touch_opacity) + "\n"
        "touch_places = " + q(s.touch_places) + "\n"
        "\n"
        "# The four controller ports. controller: which controller plays the port: empty, automatic (the\n"
        "# controllers take the ports in the order each first has a button pressed); a device's identity, as\n"
        "# the settings menu writes it; or none. rumble: the controller's rumble, true or false. device:\n"
        "# controller, a GameCube controller; or wheel, the Logitech Speed Force steering wheel: a PC wheel on\n"
        "# the port is it (its wheel, pedals and force feedback), else the same controls play it (the stick\n"
        "# steers, A and B are the pedals, L and R the paddles; its force feedback is the controller's rumble).\n"
        "# Each of the GameCube controller's controls takes a list of inputs, separated by commas; an empty\n"
        "# list leaves it unused. The settings menu's Controls page sets them by pressing them.\n"
        "#   pad:<input>   the port's controller, by an Xbox pad's names: A B X Y (by position: bottom, right,\n"
        "#                 left, top; on a Switch pad A B X Y are its own A X B Y, so its letters play the\n"
        "#                 GameCube's) Start Back Guide LB RB LT RT L3 R3, the D-pad Up Down Left Right, the left\n"
        "#                 stick LSUp LSDown LSLeft LSRight and the right stick RSUp RSDown RSLeft RSRight; where the\n"
        "#                 controller has them, Misc (Share, Capture), the paddles P1 P2 P3 P4 and Touchpad\n"
        "#   key:<name>    a key, as SDL names it: A-Z, 0-9, Up, Down, Left, Right, Space, Return, Backspace,\n"
        "#                 Tab, Left Shift, Right Ctrl, F2 ... (not Escape, F1, F3, F9 or F11: the program's)\n"
        "#   mouse         the mouse's left button\n"
        "# A stick or a trigger bound to the stick's directions, the C-stick's or L and R is analogue; a key or\n"
        "# a button there presses all the way. A port with keys is always connected; the others while their\n"
        "# controller is.\n"
        "# stick_half: while held, the stick goes half as far, for gentle turns with keys or a D-pad. None by default.\n"
        "# accelerates: in a race the kart accelerates by itself; B brakes. tilt_steers: tilting the controller to\n"
        "# the sides steers in a race (one that has a motion sensor), beside the stick.\n"
        "# more_dead_zone: this much more than stick_deadzone for this player's controller alone, 0-40 percent.\n";
    for (unsigned p = 0; p < kPlayers; ++p) {
        const Player& pl = s.players[p];
        t += "\n[player" + std::to_string(p + 1) + "]\n";
        t += "controller = " + q(pl.controller) + "\n";
        t += std::string("rumble = ") + b(pl.rumble) + "\n";
        t += "rumble_strength = " + std::to_string(pl.rumble_strength) + "\n";
        t += "more_dead_zone = " + std::to_string(pl.more_dead_zone) + "\n";
        t += std::string("device = ") + (pl.wheel ? "wheel" : "controller") + "\n";
        t += std::string("dpad_steers = ") + b(pl.dpad_steers) + "\n";
        t += std::string("accelerates = ") + b(pl.accelerates) + "\n";
        t += std::string("tilt_steers = ") + b(pl.tilt_steers) + "\n";
        for (unsigned c = 0; c < kControlCount; ++c) {
            std::string list;
            for (size_t i = 0; i < pl.controls[c].size(); ++i) list += (i ? ", " : "") + binding_text(pl.controls[c][i]);
            t += kControlNames[c];
            t += list.empty() ? " =" : " = " + q(list);  // (a key can be called #)
            t += "\n";
        }
    }
    t += "\n"
         "[console]\n"
         "# What the game reads as the GameCube's own settings, from the next start.\n"
         "# language: english, german, french, spanish or italian: the European disc's five; the USA disc has\n"
         "# english only, and reads any other as english.\n"
         "language = " + std::string(kLanguageNames[s.language < 5 ? s.language : 0]) + "\n"
         "# sound: mono or stereo (the game's own sound options add Surround).\n"
         "sound = " + std::string(s.sound == 0 ? "mono" : "stereo") + "\n"
         "# progressive: true, progressive scan (480p), set at start-up without the game's question (hold B\n"
         "# then to be asked); false, interlaced, as on a television. The game saves the player's answer here,\n"
         "# as the console keeps it in its SRAM.\n"
         "progressive = " + b(s.progressive) + "\n"
         "# component_cable: whether the console has a component cable (its hardware, not a saved setting). The\n"
         "# game asks about progressive scan only with one; without one it stays interlaced.\n"
         "component_cable = " + b(s.component_cable) + "\n"
         "# pal60: the European disc only: what the game's question at start-up offers: true, 60 Hz (EuRGB60);\n"
         "# false, 50 Hz, as a PAL television shows. The game saves the answer here.\n"
         "pal60 = " + b(s.eu_rgb60) + "\n"
         "# skip_opening: the opening film passed by, straight to the title screen (Start is pressed for you).\n"
         "skip_opening = " + b(s.skip_opening) + "\n"
         "# lap_times: at the end of each lap its time, and how far it is from your best on that course.\n"
         "lap_times = " + b(s.lap_times) + "\n"
         "# mods: files in the folder mods (beside this one) named as the disc's are used in their place, from the next start:\n"
         "# mods/Course/... or mods/<any name>/Course/...; a folder whose name begins with _ is put aside.\n"
         "mods = " + b(s.mods) + "\n"
         "# disc_speed: how fast the disc drive reads: console (its loading times), 2x, 4x, 8x, or instant (as\n"
         "# fast as this computer reads the image). Takes effect at once; how the game plays doesn't change.\n"
         "disc_speed = " + (s.disc_speed == 1 ? std::string("console") : s.disc_speed == 0 ? std::string("instant") : std::to_string(s.disc_speed) + "x") + "\n"
         "\n"
         "[network]\n"
         "# LAN play, from the next start. lan: true fits the Broadband Adapter, and the game offers LAN play;\n"
         "# each console of a LAN game is a copy of the game, on this computer or another. port: the UDP port\n"
         "# they all use (1024-65535). multicast: true reaches the copies on this computer and its local\n"
         "# network. peers: other computers to reach as well (another network, over a VPN), by name or\n"
         "# address, each with :port if it uses another, separated by commas.\n"
         "lan = " + b(s.lan) + "\n"
         "port = " + std::to_string(s.lan_port) + "\n"
         "multicast = " + b(s.lan_multicast) + "\n"
         "peers = " + q(s.lan_peers) + "\n";
    return t;
}

std::filesystem::path settings_file(const std::filesystem::path& folder) { return folder / "mkdd.ini"; }

namespace {
// The text each settings file held when this program last read or wrote it (from The Simpsons: Road
// Rage QilinRecomp), so that an edit made meanwhile is told from this program's own.
std::mutex& g_settings_lock = *new std::mutex;
std::map<std::filesystem::path, std::string>& g_seen = *new std::map<std::filesystem::path, std::string>;

std::filesystem::path with_suffix(std::filesystem::path file, const char* suffix) {
    file += suffix;
    return file;
}

// With g_settings_lock held, after this snapshot is known to be current.
void remember_good(const std::filesystem::path& file, const std::string& text) {
    namespace fs = std::filesystem;
    const auto copy = with_suffix(file, ".good");
    std::error_code ec;
    const auto status = fs::symlink_status(qilin::rt::storage_path(copy), ec);
    if (status.type() == fs::file_type::not_found) {
        if (qilin::rt::write_new_file_atomically(copy, text, &ec)) return;
    } else if (!ec && fs::is_regular_file(status)) {
        std::string previous;
        bool missing = false;
        if (qilin::settings_io::read_text(copy, previous, missing) &&
            (previous == text || qilin::rt::write_file_atomically(copy, text, &ec))) return;
    }
    qilin::rt::log("settings: the last good copy %s couldn't be updated%s%s", qilin::utf8_path(copy).c_str(),
                   ec ? ": " : "", ec ? ec.message().c_str() : "");
}

// Each setting's line of the file's text, "section.name" to its value.
std::map<std::string, std::string> setting_lines(const std::string& text) {
    std::map<std::string, std::string> out;
    std::string section;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') section = line.substr(1, line.find(']') - 1);
        else if (const size_t eq = line.find(" ="); eq != std::string::npos)
            out[section + "." + line.substr(0, eq)] = trim(line.substr(eq + 2));
    }
    return out;
}
}  // namespace

bool waits_for_start(const Settings& chosen, const Settings& started) {
    if (chosen.language != started.language || chosen.component_cable != started.component_cable || chosen.lan != started.lan || chosen.mods != started.mods) return true;
    return chosen.lan && (chosen.lan_port != started.lan_port || chosen.lan_multicast != started.lan_multicast || chosen.lan_peers != started.lan_peers);
}

std::string changed_settings(const Settings& s) {
    const auto usual = setting_lines(settings_text(default_settings()));
    std::string out;
    for (const auto& [name, value] : setting_lines(settings_text(s))) {
        const auto at = usual.find(name);
        if (at != usual.end() && at->second == value) continue;
        // (A device's identity or name, or an address, can say who the player is: only that it's set.)
        const bool own = name.ends_with(".controller") || name == "sound.device" || name == "display.monitor" || name == "network.peers";
        out += (out.empty() ? "" : ", ") + name + " = " + (own && !value.empty() && value != "none" ? "(set)" : value);
    }
    return out.empty() ? "none" : out;
}

namespace {

bool write_settings(const std::filesystem::path& file, const Settings& s, std::string* why,
                    const std::string* expected = nullptr, bool expect_missing = false) {
    namespace fs = std::filesystem;
    namespace rt = qilin::rt;
    const auto fail = [why](std::string reason) {
        if (why) *why = std::move(reason);
        return false;
    };
    if (!s.save_allowed)
        return fail("saving is off this run, so the file as it was at the start isn't lost (the log's first settings lines say why)");
    const auto text = settings_text(s);
    if (text.size() > qilin::settings_io::max_settings_bytes) return fail("the settings are larger than a settings file may be");

    const std::lock_guard hold(g_settings_lock);
    if (!rt::valid_file_path(file)) return fail("invalid settings path");
    std::error_code ec;
    auto target = rt::storage_path(file);
    const auto status = fs::symlink_status(target, ec);
    if (fs::is_symlink(status)) {
        target = fs::canonical(target, ec);
        if (ec) return fail("the link to the settings file could not be resolved: " + ec.message());
    } else if (status.type() != fs::file_type::not_found && ec) {
        return fail("cannot inspect the settings file: " + ec.message());
    }
    std::string current;
    bool missing = false;
    const bool exists = qilin::settings_io::read_text(target, current, missing);
    if (!exists && (!missing || fs::is_symlink(status))) return fail("the existing settings could not be read safely");
    if ((expected && (!exists || current != *expected)) || (expect_missing && exists))
        return fail("the settings file changed while it was being read");
    if (exists && current != text) {
        const auto baseline = g_seen.find(file);
        if (baseline == g_seen.end() || baseline->second != current) {
            const auto aside = qilin::settings_io::keep_copy(with_suffix(file, ".edited"), current);
            if (aside.empty()) return fail("the edit made outside the game couldn't be backed up");
            rt::log("settings: %s was changed outside the game; the edit is kept as %s", qilin::utf8_path(file).c_str(),
                    qilin::utf8_path(aside.filename()).c_str());
        }
    }
    const bool written = exists ? current == text || rt::write_file_atomically(target, text, &ec)
                                : rt::write_new_file_atomically(target, text, &ec);
    if (!written) return fail(ec ? ec.message() : "an unknown error");
    g_seen[file] = text;
    remember_good(file, text);
    if (why) why->clear();
    return true;
}

}  // namespace

bool save_settings(const std::filesystem::path& folder, const Settings& s, std::string* why) {
    return write_settings(settings_file(folder), s, why);
}

void save_settings_later(const std::filesystem::path& folder, const Settings& s) {
    if (!s.save_allowed) {
        std::string reason;
        (void)save_settings(folder, s, &reason);  // (no write: only the reason)
        qilin::rt::log("the settings can't be saved to %s: %s", qilin::utf8_path(settings_file(folder)).c_str(), reason.c_str());
        return;
    }
    qilin::host::file_writes().post(
        [folder, copy = s]() -> std::string {
            std::string reason;
            if (save_settings(folder, copy, &reason)) return {};
            const std::string where = qilin::utf8_path(settings_file(folder));
            qilin::rt::log("the settings can't be saved to %s: %s", where.c_str(), reason.c_str());
            return "The settings couldn't be saved to " + where + " (" + reason + "): they last until the game closes. Change one again to retry.";
        },
        qilin::host::kSettingsFileSlot);
}

bool save_settings_after_others(const std::filesystem::path& folder, const Settings& s, std::string* why) {
    if (!qilin::host::file_writes().wait()) {
        if (why) *why = "the previous file writes have not finished";
        return false;
    }
    return save_settings(folder, s, why);
}

namespace {
bool wide_settings(const std::string& text) {
    return text.starts_with("\xFF\xFE") || text.starts_with("\xFE\xFF");
}

// What a power cut or full disk can leave behind: only an encoding mark, blanks or zeros.
bool emptied(std::string_view raw) {
    if (raw.starts_with("\xEF\xBB\xBF")) raw.remove_prefix(3);
    return raw.find_first_not_of(std::string_view("\0 \t\r\n", 5)) == std::string::npos;
}
// A part of the file lost that way: zeros in it (text has none, but for a file kept as UTF-16, which begins with
// its mark), or the last good copy cut short within a line.
bool torn(const std::string& raw, std::string_view decoded, const std::string& good) {
    if (decoded.contains('\0')) return true;
    if (decoded.ends_with('\n') || decoded.ends_with('\r') || !good.starts_with(raw) || good.size() <= raw.size())
        return false;
    const auto last = wide_settings(good) ? utf8_from_utf16(good) : good;
    return last.starts_with(decoded) && !emptied(std::string_view(last).substr(decoded.size()));
}

bool read_good(const std::filesystem::path& file, std::string& text, Settings& settings) {
    bool missing = false;
    std::string error;
    return qilin::settings_io::read_text(with_suffix(file, ".good"), text, missing) &&
           !emptied(wide_settings(text) ? utf8_from_utf16(text) : text) && parse_settings(text, settings, error);
}
}  // namespace

Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems) {
    const std::filesystem::path file = settings_file(folder);
    std::string text;
    bool missing = false;
    bool found;
    {
        const std::lock_guard hold(g_settings_lock);
        found = qilin::settings_io::read_text(file, text, missing);
        if (found) g_seen[file] = text;
        else g_seen.erase(file);
    }
    if (found) {
        const bool wide = wide_settings(text);
        const auto wide_text = wide ? utf8_from_utf16(text) : std::string{};
        const std::string_view decoded = wide ? wide_text : text;
        const bool blank = emptied(decoded);
        // An emptied file read as "every setting at its default", and the next save made that last. The copy of
        // the last file that read whole is taken instead.
        if (blank || decoded.contains('\0') || (!decoded.ends_with('\n') && !decoded.ends_with('\r'))) {
            Settings s;
            std::string last;
            if (read_good(file, last, s) && (blank || torn(text, decoded, last))) {
                const auto damaged = qilin::settings_io::keep_copy(with_suffix(file, ".damaged"), text);
                s.save_allowed = !damaged.empty();
                const bool kept = s.save_allowed && write_settings(file, s, nullptr, &text);
                qilin::rt::log("settings: %s was empty or cut short: the last good copy is used%s", qilin::utf8_path(file).c_str(), kept ? " and written back" : "");
                if (problems) {
                    problems->push_back("mkdd.ini was damaged (a power cut or a full disk): the settings are those of its last good copy.");
                    if (!kept) problems->push_back("mkdd.ini could not be repaired on disk.");
                }
                return s;
            }
        }
        Settings s;
        std::string error;
        if (parse_settings(text, s, error)) {
            qilin::rt::log("settings: read %s", qilin::utf8_path(file).c_str());
            if (!blank)  // (on the file thread: the start doesn't wait for a disk's sync)
                qilin::host::file_writes().post([file, snapshot = std::move(text)]() -> std::string {
                    const std::lock_guard hold(g_settings_lock);
                    const auto last = g_seen.find(file);
                    std::string current;
                    bool no_file = false;
                    if (last != g_seen.end() && last->second == snapshot &&
                        qilin::settings_io::read_text(file, current, no_file) && current == snapshot)
                        remember_good(file, snapshot);
                    return {};
                });
            return s;
        }
        // A mistake in the file (an edit, a setting from another version) needn't stop the game: the
        // lines that read are kept, the others go back to their defaults, and the file as it was is
        // kept beside it as mkdd.ini.bad.
        std::vector<std::string> errors;
        s = parse_settings_keeping_going(text, errors);
        const auto bad = qilin::settings_io::keep_copy(with_suffix(file, ".bad"), text);
        const bool backed_up = !bad.empty();
        // (A file that is something else altogether can have half a million such lines.)
        for (size_t i = 0; i < errors.size() && i < 50; ++i)
            qilin::rt::log("settings: %s, %s: left at its default", qilin::utf8_path(file).c_str(), errors[i].c_str());
        s.save_allowed = backed_up;
        const bool kept = backed_up && write_settings(file, s, nullptr, &text);
        qilin::rt::log("settings: %zu line%s of %s didn't read%s", errors.size(), errors.size() == 1 ? "" : "s", qilin::utf8_path(file).c_str(),
                       kept ? " (the original is kept beside it; the rest is kept)" : "");
        if (problems) {
            problems->push_back("mkdd.ini: " + std::to_string(errors.size()) + (errors.size() == 1 ? " line" : " lines") +
                                " didn't read and went back to the default" + (backed_up ? " (the old file is " + qilin::utf8_path(bad.filename()) + ")" : "") + ":");
            if (!kept) problems->push_back("  The settings file could not be repaired on disk.");
            for (size_t i = 0; i < errors.size() && i < 3; ++i) problems->push_back("  " + errors[i]);
            if (errors.size() > 3) problems->push_back("  ... (the log has the rest)");
            if (!s.save_allowed) problems->push_back("  Settings changes won't be saved this run.");
        }
        return s;
    }
    if (!missing) {
        Settings s = default_settings();
        std::string last;
        const bool have_copy = read_good(file, last, s);
        s.save_allowed = false;
        qilin::rt::log("settings: cannot read %s: using %s and preserving the file", qilin::utf8_path(file).c_str(),
                       have_copy ? "the last good copy" : "defaults");
        if (problems) {
            if (have_copy) problems->push_back("mkdd.ini couldn't be read. The last good copy is in use and changes won't be saved this run.");
            else problems->push_back("mkdd.ini couldn't be read. The defaults are in use and changes won't be saved this run.");
        }
        return s;
    }
    Settings s = default_settings();
    // A folder that can't be written (read-only, full) needn't stop the game: the defaults, said so.
    if (std::string why; !write_settings(file, s, &why, nullptr, true)) {
        qilin::rt::log("settings: %s can't be written (%s): playing with the defaults, and changes made in the menu won't be kept",
                       qilin::utf8_path(file).c_str(), why.c_str());
        if (problems) problems->push_back("The settings can't be written to " + qilin::utf8_path(file) + " (" + why + "): what you change lasts until the game closes.");
    } else {
        qilin::rt::log("settings: wrote the defaults to %s", qilin::utf8_path(file).c_str());
    }
    s.first_start = true;
    return s;
}

}  // namespace mkdd
