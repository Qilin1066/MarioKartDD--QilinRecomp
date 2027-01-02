// The settings file (mkdd/src/settings.cpp): what it writes reads back
// the same, edits are read, and mistakes are reported with their line.
#include <array>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <filesystem>
#include <fstream>
#include <future>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "lan.hpp"
#include "menu_text.hpp"
#include "stop_words.hpp"
#include "disc_names.hpp"
#include "settings.hpp"
#include "qilin/host/file_worker.hpp"
#include "qilin/host/pad.hpp"
#include "qilin/host/settings_storage.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/options.hpp"

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
void check(bool ok, const std::string& what) { check(ok, what.c_str()); }

bool same(const mkdd::Settings& a, const mkdd::Settings& b) {
    if ( a.fullscreen != b.fullscreen || a.monitor != b.monitor || a.aspect_w != b.aspect_w ||
        a.aspect_h != b.aspect_h || a.hud != b.hud || a.hud_placement != b.hud_placement || a.hud_inset_x != b.hud_inset_x ||
        a.hud_inset_y != b.hud_inset_y || a.hud_size != b.hud_size || a.hud_hidden != b.hud_hidden || a.soft_bars != b.soft_bars || a.speedometer != b.speedometer || a.show_inputs != b.show_inputs || a.camera_view != b.camera_view || a.lap_times != b.lap_times || a.mods != b.mods || a.whole_karts != b.whole_karts ||
        a.music_volume != b.music_volume || a.effects_volume != b.effects_volume || a.voices_volume != b.voices_volume || a.key_ramp_ms != b.key_ramp_ms ||
        a.tilt_full != b.tilt_full || a.skip_opening != b.skip_opening || a.scaling != b.scaling || a.smooth != b.smooth || a.smaa != b.smaa ||
        a.fsr != b.fsr || a.sharpness != b.sharpness || a.fsr3 != b.fsr3 || a.fsr3_frame_generation != b.fsr3_frame_generation || a.look != b.look || a.scanlines != b.scanlines || a.mask != b.mask ||
        a.brightness != b.brightness || a.contrast != b.contrast || a.gamma != b.gamma || a.saturation != b.saturation || a.colour_aid != b.colour_aid || a.colour_aid_strength != b.colour_aid_strength ||
        a.scale != b.scale || a.low_end_gpu != b.low_end_gpu || a.anisotropy != b.anisotropy || a.msaa != b.msaa || a.lod_bias != b.lod_bias || a.true_color != b.true_color || a.vsync != b.vsync ||
        a.frame_rate != b.frame_rate || a.frame_rate_hz != b.frame_rate_hz || a.menu_scale != b.menu_scale || a.menu_language != b.menu_language || a.low_latency != b.low_latency || a.gpu != b.gpu ||
        a.performance_overlay != b.performance_overlay || a.match_refresh != b.match_refresh ||
        a.variable_refresh != b.variable_refresh || a.volume != b.volume || a.mute_unfocused != b.mute_unfocused ||
        a.sound_output != b.sound_output || a.sound_device != b.sound_device || a.sound_latency_ms != b.sound_latency_ms || a.stick_deadzone != b.stick_deadzone ||
        a.stick_threshold != b.stick_threshold || a.trigger_threshold != b.trigger_threshold ||
        a.rumble_strength != b.rumble_strength || a.language != b.language || a.sound != b.sound || a.progressive != b.progressive ||
        a.eu_rgb60 != b.eu_rgb60 || a.component_cable != b.component_cable || a.disc_speed != b.disc_speed || a.reset != b.reset || a.mute != b.mute ||
        a.muted != b.muted || a.phone_rumble != b.phone_rumble || a.mono != b.mono || a.balance != b.balance || a.night != b.night ||
        a.lan != b.lan || a.lan_port != b.lan_port || a.lan_multicast != b.lan_multicast || a.lan_peers != b.lan_peers ||
        a.texture_dump != b.texture_dump || a.texture_load != b.texture_load || a.window_width != b.window_width ||
        a.window_height != b.window_height || a.window_x != b.window_x || a.window_y != b.window_y || a.window_maximized != b.window_maximized ||
        a.pause_unfocused != b.pause_unfocused || a.pause_asleep != b.pause_asleep || a.pause_on_disconnect != b.pause_on_disconnect || a.touch != b.touch || a.touch_size != b.touch_size ||
        a.keep_speed != b.keep_speed || a.overlay_short != b.overlay_short || a.stick_range != b.stick_range || a.stick_curve != b.stick_curve ||
        !std::equal(std::begin(a.hotkeys), std::end(a.hotkeys), std::begin(b.hotkeys)) || a.touch_opacity != b.touch_opacity || a.touch_places != b.touch_places)
        return false;
    for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
        if (a.players[p].controller != b.players[p].controller || a.players[p].rumble != b.players[p].rumble || a.players[p].rumble_strength != b.players[p].rumble_strength || a.players[p].more_dead_zone != b.players[p].more_dead_zone || a.players[p].wheel != b.players[p].wheel || a.players[p].dpad_steers != b.players[p].dpad_steers || a.players[p].accelerates != b.players[p].accelerates || a.players[p].tilt_steers != b.players[p].tilt_steers) return false;
        for (unsigned c = 0; c < mkdd::kControlCount; ++c)
            if (a.players[p].controls[c] != b.players[p].controls[c]) return false;
    }
    return true;
}

// The error a text gives, or "" if it reads.
std::string error_of(const std::string& text) {
    mkdd::Settings s;
    std::string e;
    return mkdd::parse_settings(text, s, e) ? "" : e;
}
bool error_has(const std::string& text, const char* part) { return error_of(text).find(part) != std::string::npos; }

#include "settings_cross_regressions.inc"

}  // namespace

int main() {
    {   // The disc found by its name in an iPad app's folder.
        using mkdd::DiscName;
        using mkdd::disc_name;
        bool images = true, packed = true, others = true;
        for (const char* n : {"a.iso", "Double Dash.ISO", "a.gcm", "a.ciso", "a.gcz", "a.wia", "a.rvz", "a.tgc", "a.iso.001", "a.rvz.part1", "a.iso.part01"}) images = images && disc_name(n) == DiscName::image;
        for (const char* n : {"a.zip", "a.7z", "a.iso.gz", "a.ISO.XZ", "a.zst", "a.bz2", "a.7z.001"}) packed = packed && disc_name(n) == DiscName::packed;
        for (const char* n : {"", ".iso", "._a.iso", "a.iso.002", "a.part2", "a.z01", "mkdd.ini", "a.gci", "iso", "a.001"}) others = others && disc_name(n) == DiscName::none;
        check(images && packed && others, "disc images, archives and first parts are told from everything else by their names");
    }
    {
        mkdd::Settings display;
        display.scale = 3;
        display.anisotropy = 8;
        display.draw_distance = 4;
        display.scaling = qilin::host::Scaling::stretch;
        const std::string saved = mkdd::settings_text(display);
        mkdd::set_original_display(display, true);
        check(display.scaling == qilin::host::Scaling::fit, "Original keeps the console picture's shape");
        check(display.scale == 1 && display.anisotropy == 1, "Original uses native resolution and filtering");
        check(display.draw_distance == 1, "Original sees as far as the console");
        check(mkdd::settings_text(display) == saved, "Original does not change the saved picture settings");
        mkdd::set_original_display(display, false);
        check(display.scaling == qilin::host::Scaling::stretch, "leaving Original restores stretch scaling");
        check(display.scale == 3 && display.anisotropy == 8 && display.draw_distance == 4, "leaving Original restores the enhanced settings");
    }
    test_cross_game_settings();
    {
        std::vector<std::string> errors;
        const auto settings = mkdd::parse_settings_keeping_going("[display]\nvsync = invalid\nvsync = false\nvsync = true\n", errors);
        check(!settings.vsync && errors.size() == 2 && errors.back().find("set twice") != std::string::npos,
              "settings recovery keeps the first valid declaration of a key");
        errors.clear();
        const auto recovered = mkdd::parse_settings_keeping_going("[old]\nfuture = \"unterminated\n  [display]\nvsync = false\n", errors);
        check(!recovered.vsync && errors.size() == 1, "recovery skips unknown section contents until the next header");
    }
    using mkdd::Binding;
    namespace host = qilin::host;
    const mkdd::Settings d = mkdd::default_settings();

    {
        // The face buttons by their letters (pad.hpp, face_buttons): south, east, west, north.
        using L = host::FaceLabel;
        using Faces = std::array<uint32_t, 4>;
        const Faces positional{host::kPadA, host::kPadB, host::kPadX, host::kPadY};
        check(host::face_buttons({L::a, L::b, L::x, L::y}) == positional, "faces: an Xbox pad goes by position");
        const Faces nintendo = host::face_buttons({L::b, L::a, L::y, L::x});
        check(nintendo == Faces{host::kPadX, host::kPadA, host::kPadY, host::kPadB},
              "faces: a Switch pad's letters are the GameCube's (its A east, B south, X north, Y west)");
        check(host::face_buttons({L::a, L::x, L::b, L::y}) == positional,
              "faces: a GameCube-style pad (A X B Y) is by position already");
        check(host::face_buttons({L::other, L::other, L::other, L::other}) == positional &&
                  host::face_buttons({L::unknown, L::unknown, L::unknown, L::unknown}) == positional &&
                  host::face_buttons({L::a, L::b, L::unknown, L::y}) == positional,
              "faces: a PlayStation pad, or one SDL can't say, goes by position");
        check(host::face_buttons({L::a, L::a, L::x, L::y}) == positional, "faces: a letter twice goes by position");
        // The defaults on a Switch pad: the buttons marked A, B, X, Y play the GameCube's.
        const auto default_face = [&](mkdd::Control c) -> int {
            for (const Binding& b : d.players[0].controls[c])
                for (std::size_t i = 0; i < nintendo.size(); ++i)
                    if (b.kind == Binding::kPad && b.pad == nintendo[i]) return static_cast<int>(i);
            return -1;
        };
        check(default_face(mkdd::kCtlA) == 1 && default_face(mkdd::kCtlB) == 0 && default_face(mkdd::kCtlX) == 3 &&
                  default_face(mkdd::kCtlY) == 2,
              "faces: the defaults put A on a Switch pad's A (east), B on its B (south), X on X, Y on Y");
    }
    {
        mkdd::Settings s;
        std::string e;
        check(!mkdd::default_settings().texture_dump && mkdd::default_settings().texture_load &&
                  mkdd::parse_settings("[display]\ntexture_dump = true\ntexture_load = false\n", s, e) && s.texture_dump && !s.texture_load &&
                  error_has("[display]\ntexture_dump = yes\n", "texture_dump is true or false"),
              "texture packs: dumping off and loading on by default, both switches read");
    }
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings(mkdd::settings_text(d), s, e) && same(s, d), "the defaults read back as written");
    }
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("", s, e) && same(s, d), "an empty file means the defaults");
    }
    {
        // The defaults themselves (docs/runtime.md's tables).
        const auto& one = d.players[0].controls;
        const auto& four = d.players[3].controls;
        check(one[mkdd::kCtlA].size() == 2 && one[mkdd::kCtlA][0] == Binding{Binding::kPad, host::kPadA, {}} &&
                  one[mkdd::kCtlA][1] == Binding{Binding::kKey, 0, "X"},
              "player one's A: pad A and the X key");
        check(one[mkdd::kCtlB][0].pad == host::kPadX && one[mkdd::kCtlX][0].pad == host::kPadB && one[mkdd::kCtlY][0].pad == host::kPadY,
              "the face buttons by position: pad X is B, pad B is X");
        check(one[mkdd::kCtlZ].size() == 3 && one[mkdd::kCtlL][0].pad == host::kPadLT && one[mkdd::kCtlR][0].pad == host::kPadRT,
              "Z on both shoulder buttons, L and R on the triggers");
        check(one[mkdd::kCtlStickUp][0].pad == host::kPadLSUp && one[mkdd::kCtlCLeft][0].pad == host::kPadRSLeft &&
                  one[mkdd::kCtlUp][0].pad == host::kPadUp,
              "the stick, the C-stick and the D-pad each on their own");
        bool keys = false;
        for (unsigned c = 0; c < mkdd::kControlCount; ++c)
            for (const Binding& b : four[c]) keys = keys || b.kind != Binding::kPad;
        check(!keys && four[mkdd::kCtlA].size() == 1 && four[mkdd::kCtlA][0].pad == host::kPadA,
              "the other players have the pad's defaults and no keys");
        check(d.language == 0 && d.sound == 1 && d.progressive && !d.eu_rgb60, "the console's defaults: English, stereo, progressive");
        check(d.component_cable, "a component cable by default (the game offers progressive scan)");
        check(d.reset.empty() && d.mute.empty(), "the reset button and the mute aren't bound by default");
        check(!d.muted && !d.mono && !d.night && d.balance == 0, "the sound is the game's own by default");
        check(!d.phone_rumble && d.players[0].rumble, "the phone's own motor is off by default, the controllers' on");
        mkdd::Settings old;
        std::string why;
        check(mkdd::parse_settings("[controls]\nrumble_strength = 60\n", old, why) && !old.phone_rumble && old.rumble_strength == 60,
              "a settings file from before the phone's switch: off");
        check(mkdd::parse_settings("[controls]\nphone_rumble = true\n", old, why) && old.phone_rumble, "and switched on");
#if defined(QILIN_ANDROID)
        check(d.frame_rate == mkdd::FrameRate::original, "Android defaults to the game's frame rate");
#else
        check(d.frame_rate == mkdd::FrameRate::display, "desktop defaults to display-rate presentation");
#endif
        check(d.aspect_w == 0 && d.hud == mkdd::Hud::edges && d.low_latency && !d.smaa && !d.fsr,
              "the display's defaults");
    }
    {
        mkdd::Settings s;
        std::string e;
        const bool ok = mkdd::parse_settings(
            "[Display]\n"
            "render_resolution = 3   # sharper\n"
            "\n"
            "[Player2]\n"
            "  Z = pad:Y , KEY:Right Shift,mouse\n"
            "start =\n"
            "stick_up = pad:lsup, key:W\n",
            s, e);
        check(ok && s.scale == 3, "render_resolution is read, sections and names in any case");
        const auto& c = s.players[1].controls;
        check(ok && c[mkdd::kCtlZ].size() == 3 && c[mkdd::kCtlZ][0].pad == host::kPadY && c[mkdd::kCtlZ][1].kind == Binding::kKey &&
                  c[mkdd::kCtlZ][1].key == "Right Shift" && c[mkdd::kCtlZ][2].kind == Binding::kMouse,
              "a control takes pads, keys with spaces in their names, and the mouse");
        check(ok && c[mkdd::kCtlStart].empty(), "an empty list leaves a control unused");
        check(ok && c[mkdd::kCtlStickUp].size() == 2 && c[mkdd::kCtlStickUp][0].pad == host::kPadLSUp, "a stick's direction by name");
        mkdd::Settings untouched = s;
        untouched.scale = d.scale;
        for (unsigned k : {unsigned(mkdd::kCtlZ), unsigned(mkdd::kCtlStart), unsigned(mkdd::kCtlStickUp)})
            untouched.players[1].controls[k] = d.players[1].controls[k];
        check(ok && same(untouched, d), "controls not mentioned, and the other players, keep their defaults");
    }
    check(error_of("[player1]\njab = pad:A\n").rfind("line 2: 'jab' isn't one of a GameCube controller's controls", 0) == 0,
          "an unknown control is reported with its line");
    check(error_of("[player1]\na = pad:Q\n").rfind("line 2: 'Q' isn't a pad input", 0) == 0, "an unknown pad input");
    check(error_of("[player1]\na = pad:Q\n").find("(Up Down Left Right A B X Y Start Back Guide LB RB LT RT L3 R3 LSUp LSDown LSLeft "
                                                    "LSRight RSUp RSDown RSLeft RSRight Misc P1 P2 P3 P4 Touchpad)") != std::string::npos,
          "and every pad input the file takes is named");
    check(error_of("[player1]\na = Z\n").rfind("line 2: 'Z' isn't an input", 0) == 0, "an input without its kind");
    check(error_of("[player1]\na = wheel:3\n").rfind("line 2: 'wheel' isn't a kind of input", 0) == 0, "an unknown kind of input");
    check(error_has("[player1]\na = key:\n", "needs a key's name"), "a key without a name");
    {  // the comma key, as the menu binds it (SDL names it ","), is written key:, and read back
        mkdd::Settings s = mkdd::default_settings(), back;
        s.players[0].controls[mkdd::kCtlA] = {Binding{Binding::kKey, 0, ","}, Binding{Binding::kPad, host::kPadB, {}}};
        s.players[0].controls[mkdd::kCtlB] = {Binding{Binding::kPad, host::kPadA, {}}, Binding{Binding::kKey, 0, ","}};
        s.players[0].controls[mkdd::kCtlX] = {Binding{Binding::kKey, 0, "Keypad ,"}, Binding{Binding::kPad, host::kPadX, {}}};  // the keypad's
        s.players[0].controls[mkdd::kCtlY] = {Binding{Binding::kPad, host::kPadY, {}}, Binding{Binding::kKey, 0, "Keypad ,"}};
        std::string e;
        check(mkdd::parse_settings(mkdd::settings_text(s), back, e) &&
                  back.players[0].controls[mkdd::kCtlA] == s.players[0].controls[mkdd::kCtlA] &&
                  back.players[0].controls[mkdd::kCtlB] == s.players[0].controls[mkdd::kCtlB] &&
                  back.players[0].controls[mkdd::kCtlX] == s.players[0].controls[mkdd::kCtlX] &&
                  back.players[0].controls[mkdd::kCtlY] == s.players[0].controls[mkdd::kCtlY],
              "the comma key reads back from the file, first or last in a list");
        check(error_has("[player1]\na = key:, pad:B\n", "needs a key's name"), "but key: followed by another input is still a key without a name");
    }
    check(error_has("[player5]\na = pad:A\n", "there's no section [player5]") && error_has("[player0]\n", "no section") &&
              error_has("[player12]\n", "no section") && error_has("[players]\n", "no section"),
          "four players, no more");
    check(error_has("[controls]\na = pad:A\n", "[controls] has no 'a'"), "a control outside a player's section says where they go");
    for (const char* k : {"f1", "escape", "F3", "F9", "f11"})
        check(error_has(std::string("[player1]\nstart = key:") + k + "\n", "kept for the program"), "a key of the program's can't be bound");
    check(error_of("[player1]\na = pad:A\na = pad:B\n").rfind("line 3: 'a' is set twice", 0) == 0, "a control set twice");
    check(error_of("[player1]\na = pad:A\n[player2]\na = pad:A\n").empty(), "the same control in two players' sections is two settings");
    check(error_of("[player1]\r\na = pad:A\r\n").empty(), "Windows line endings");
    check(error_has("[player1]\ncontroller = same\n[player3]\ncontroller = same\n", "players 1 and 3 cannot use the same explicit controller"),
          "one device cannot be assigned to two players");
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[player1]\ncontroller = None\n[player2]\ncontroller = none\n[player3]\ncontroller =\nrumble = false\n", s, e) &&
                  s.players[0].controller == "none" && s.players[1].controller == "none" && s.players[2].controller.empty() &&
                  !s.players[2].rumble && s.players[0].rumble,
              "no controller for two players isn't a clash; automatic; rumble per player");
    }
    check(error_has("[player2]\nrumble = maybe\n", "rumble is true or false"), "a boolean that isn't");

    // [display]
    check(error_of("[display]\nrender_resolution = 9\n").rfind("line 2: render_resolution is auto or a whole number from 1 to 8", 0) == 0,
          "a resolution out of range");
    check(error_has("[display]\nrender_resolution = x2\n", "whole number") && error_has("[display]\nrender_resolution = -1\n", "whole number") &&
              error_has("[display]\nrender_resolution =\n", "whole number") && error_has("[display]\nrender_resolution = 99999\n", "whole number") &&
              error_has("[display]\nrender_resolution = autox\n", "whole number"),
          "a resolution that isn't a number");
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[display]\nrender_resolution = auto\nmatch_refresh = false\nvariable_refresh = true\n", s, e) &&
                  s.scale == 0 && !s.match_refresh && s.variable_refresh,
              "auto resolution and the refresh switches");
#if defined(QILIN_ANDROID)
        check(mkdd::render_scale(s, 720) == 1 && mkdd::render_scale(s, 1080) == 1 && mkdd::render_scale(s, 0) == 1,
              "Android auto renders at the original resolution at any display size");
#else
        check(mkdd::render_scale(s, 480) == 1 && mkdd::render_scale(s, 481) == 2 && mkdd::render_scale(s, 1080) == 3 &&
                  mkdd::render_scale(s, 2160) == 5 && mkdd::render_scale(s, 9000) == 8 && mkdd::render_scale(s, 0) == 3,
              "auto: the smallest multiple of 480 lines that fills the window, 1 to 8");
#endif
        s.scale = 4;
        check(mkdd::render_scale(s, 480) == 4, "a set resolution is itself");
    }
    {  // AMD FSR 3: off by default; each mode only where the scene it takes has twice the console's lines
        mkdd::Settings s;
        std::string e;
        check(mkdd::Settings{}.fsr3 == mkdd::Fsr3::off && !mkdd::Settings{}.fsr3_frame_generation, "FSR 3 is off by default");
        check(mkdd::parse_settings("[display]\nfsr3 = quality\nfsr3_frame_generation = true\n", s, e) && s.fsr3 == mkdd::Fsr3::quality &&
                  s.fsr3_frame_generation && mkdd::settings_text(s).find("\nfsr3 = quality\n") != std::string::npos,
              "fsr3 and fsr3_frame_generation are read and written back");
        check(error_has("[display]\nfsr3 = ultra\n", "fsr3"), "an FSR 3 mode that isn't one");
        check(mkdd::fsr3_min_scale(mkdd::Fsr3::native) == 2 && mkdd::fsr3_min_scale(mkdd::Fsr3::quality) == 3 &&
                  mkdd::fsr3_min_scale(mkdd::Fsr3::balanced) == 4 && mkdd::fsr3_min_scale(mkdd::Fsr3::performance) == 4,
              "FSR 3's modes need render resolution 2x (native), 3x (quality), 4x (balanced, performance)");
        check(mkdd::fsr3_in_effect(s, 3, true) == mkdd::Fsr3::off, "FSR 3 on a device without it leaves the picture to MSAA");
        check(mkdd::fsr3_in_effect(s, 2) == mkdd::Fsr3::off && mkdd::fsr3_in_effect(s, 3) == mkdd::Fsr3::quality,
              "below its render resolution a mode isn't in effect (MSAA is used)");
        check(mkdd::fsr3_ratio(mkdd::Fsr3::off) == 0.0f && mkdd::fsr3_ratio(mkdd::Fsr3::native) == 1.0f &&
                  mkdd::fsr3_ratio(mkdd::Fsr3::performance) == 2.0f,
              "FSR 3's ratios");
    }
    {
        mkdd::Settings s;
        std::string e;
        const bool ok = mkdd::parse_settings("[display]\npreset = desktop\nanisotropy = 4\n", s, e);
        check(ok && s.scale == 0 && s.anisotropy == 4, "a preset, then a key that overrides it");
        check(s.msaa == 4 && mkdd::Settings{}.msaa == 1, "multisampling: off by default, 4x in the desktop preset");
        {
            mkdd::Settings m;
            check(mkdd::parse_settings("[display]\nmsaa = off\n", m, e) && m.msaa == 1 && mkdd::parse_settings("[display]\nmsaa = 2\n", m, e) &&
                      m.msaa == 2 && mkdd::settings_text(m).find("\nmsaa = 2\n") != std::string::npos &&
                      mkdd::settings_text(mkdd::Settings{}).find("\nmsaa = off\n") != std::string::npos,
                  "msaa: off, 2, 4 or 8, written back as read");
            mkdd::Settings back;
            m.msaa = 8;
            check(mkdd::parse_settings(mkdd::settings_text(m), back, e) && back.msaa == 8, "msaa = 8 read back from the file written");
            check(error_has("[display]\nmsaa = 3\n", "msaa is off, 2, 4 or 8") && error_has("[display]\nmsaa = 16\n", "msaa is off, 2, 4 or 8") &&
                      error_has("[display]\nmsaa = 0\n", "msaa is off, 2, 4 or 8") && error_has("[display]\nmsaa = x4\n", "msaa is off, 2, 4 or 8"),
                  "msaa that isn't off or a power of two up to 8");
            mkdd::Settings kept;
            mkdd::parse_settings("[display]\nmsaa = 16\n", kept, e);
            check(kept.msaa == 1, "an msaa out of range keeps the default");
        }
        check(!mkdd::parse_settings("[display]\npreset = huge\n", s, e) && e.find("presets are") != std::string::npos,
              "an unknown preset");
        check(error_has("[display]\nanisotropy = 3\n", "1, 2, 4, 8 or 16") && error_has("[display]\nanisotropy = 32\n", "from 1 to 16"),
              "anisotropy is a power of two up to 16");
        mkdd::Settings o, l, t;
        std::string eo;
        check(mkdd::parse_settings("[display]\npreset = original\n", o, eo) && !o.true_color && o.scale == 1 &&
                  mkdd::parse_settings("[display]\npreset = low-end\n", l, eo) && l.true_color &&
                  mkdd::parse_settings("[display]\npreset = original\ntrue_color = true\n", t, eo) && t.true_color && s.true_color,
              "true colour: off in the original preset alone, and a key of its own");
        check(mkdd::parse_settings("[display]\nsmaa = true\nfsr = true\npreset = original\n", o, eo) && !o.smaa && !o.fsr &&
                  mkdd::parse_settings("[display]\npreset = original\nsmaa = true\n", o, eo) && o.smaa,
              "the original preset turns SMAA and FSR off; a key after it turns one on");
        check(mkdd::parse_settings("[display]\nmsaa = 8\npreset = low-end\n", o, eo) && o.msaa == 1 &&
                  mkdd::parse_settings("[display]\nmsaa = 8\npreset = original\n", o, eo) && o.msaa == 1,
              "the original and low-end presets turn multisampling off");
    }
    {
        // The picture's shape.
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[display]\naspect = 16:9\nhud = middle\n", s, e) && s.aspect_w == 16 && s.aspect_h == 9 &&
                  s.hud == mkdd::Hud::middle,
              "an aspect ratio and the HUD's place");
        check(mkdd::aspect_ratio(s, 2.0f) > 1.777f && mkdd::aspect_ratio(s, 2.0f) < 1.778f, "a set shape is itself");
        check(mkdd::parse_settings("[display]\naspect = AUTO\n", s, e) && s.aspect_w == 0 && s.aspect_h == 0, "auto");
        check(mkdd::aspect_ratio(s, 16.0f / 9.0f) > 1.777f && mkdd::aspect_ratio(s, 1.25f) > 1.333f && mkdd::aspect_ratio(s, 1.25f) < 1.334f &&
                  mkdd::aspect_ratio(s, 6.0f) == 4.0f,
              "auto is the screen's shape, no narrower than 4:3 and no wider than 4:1");
        check(mkdd::parse_settings("[display]\naspect = 4:3\n", s, e) && mkdd::parse_settings("[display]\naspect = 64:27\n", s, e) &&
                  mkdd::parse_settings("[display]\naspect = 32:9\n", s, e) && mkdd::parse_settings("[display]\naspect = 4:1\n", s, e) &&
                  mkdd::parse_settings("[display]\naspect = 2560:1080\n", s, e),
              "4:3 to 4:1, by any whole numbers");
        for (const char* bad : {"5:4", "1:1", "9:16", "5:1", "16:0", "0:9", "16", "16:", ":9", "16:9:1", "16x9", "1.78:1", "-16:9", "16:99999", "wide"})
            check(error_has(std::string("[display]\naspect = ") + bad + "\n", "aspect is auto or width:height"), "a shape that isn't one is refused");
        check(error_has("[display]\nhud = centre\n", "hud is edges, middle or stretched"), "an unknown HUD place");
    }
    {
        // The HUD moved in from the screen's edges.
        mkdd::Settings s;
        std::string e;
        float across = 1, down = 1;
        mkdd::hud_insets(s, across, down);
        check(s.hud_placement == mkdd::HudPlacement::original && s.hud_inset_x == 0 && s.hud_inset_y == 0 && across == 0 && down == 0,
              "the HUD is where the game puts it by default");
        check(mkdd::parse_settings("[display]\nhud_placement = custom\nhud_inset_x = 5\nhud_inset_y = 25\n", s, e) &&
                  s.hud_placement == mkdd::HudPlacement::custom && s.hud_inset_x == 5 && s.hud_inset_y == 25,
              "a custom HUD placement and its insets");
        mkdd::hud_insets(s, across, down);
        check(across > 0.0499f && across < 0.0501f && down > 0.2499f && down < 0.2501f, "the insets as fractions of the picture");
        s.hud_placement = mkdd::HudPlacement::original;
        mkdd::hud_insets(s, across, down);
        check(across == 0 && down == 0, "the original placement moves nothing, whatever the insets");
        check(error_has("[display]\nhud_placement = moved\n", "hud_placement is original or custom"), "an unknown HUD placement");
        check(error_has("[display]\nhud_inset_x = 26\n", "hud_inset_x is a whole number from 0 to 25"), "an inset over 25%");
        check(error_has("[display]\nhud_inset_y = -1\n", "hud_inset_y is a whole number from 0 to 25"), "a negative inset");
    }
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[display]\nframe_rate = original\n", s, e) && s.frame_rate == mkdd::FrameRate::original &&
                  mkdd::parse_settings("[display]\nframe_rate = 60\n", s, e) && s.frame_rate == mkdd::FrameRate::original &&
                  mkdd::parse_settings("[display]\nframe_rate = Display\n", s, e) && s.frame_rate == mkdd::FrameRate::display &&
                  mkdd::parse_settings("[display]\nframe_rate = unlimited\nlow_latency = false\n", s, e) &&
                  s.frame_rate == mkdd::FrameRate::unlimited && !s.low_latency,
              "the frame rates, and low latency");
        {
            mkdd::Settings own, back;
            check(mkdd::parse_settings("[display]\nframe_rate = 144\n", own, e) && own.frame_rate == mkdd::FrameRate::custom &&
                      own.frame_rate_hz == 144 && mkdd::parse_settings(mkdd::settings_text(own), back, e) && same(own, back),
                  "a frame rate of the player's own, written and read back");
            check(error_has("[display]\nframe_rate = 30\n", "a whole number from 31 to 1000") &&
                      error_has("[display]\nframe_rate = 1001\n", "a whole number from 31 to 1000") &&
                      error_has("[display]\nframe_rate = fast\n", "frame_rate is original, display, unlimited"),
                  "a frame rate that isn't offered");
            check(mkdd::parse_settings("[display]\nmenu_scale = 150\n", own, e) && own.menu_scale == 150 &&
                      error_has("[display]\nmenu_scale = 74\n", "from 75 to 200") && error_has("[display]\nmenu_language = klingon\n", "menu_language is auto"),
                  "the menu's size");
            mkdd::apply_preset(own, mkdd::Preset::low_end);
            check(own.scale == 1 && own.aspect_w == 4 && own.frame_rate == mkdd::FrameRate::original && own.menu_scale == 150, "the low-end preset");
            mkdd::apply_preset(own, mkdd::Preset::balanced);
            check(own.scale == 2 && own.anisotropy == 4 && own.msaa == 2 && own.true_color && own.aspect_w == 0 && own.frame_rate == mkdd::FrameRate::display, "the balanced preset");
            mkdd::apply_preset(own, mkdd::Preset::desktop);
            check(own.scale == 0 && own.anisotropy == 16 && own.msaa == 4 && own.aspect_w == 0 && own.frame_rate == mkdd::FrameRate::display, "the desktop preset");
            mkdd::least_delay(own);
            mkdd::apply_preset(own, mkdd::Preset::balanced);
            check(!own.vsync && own.low_latency, "a preset leaves the least delay on");
            own.gpu = "a card";
            mkdd::picture_defaults(own);
            const mkdd::Settings usual = mkdd::default_settings();
            check(own.msaa == usual.msaa && own.anisotropy == usual.anisotropy && own.frame_rate == usual.frame_rate && own.gpu == "a card" && own.menu_scale == 150,
                  "the picture back to the defaults, and nothing else");
        }
        check(error_has("[display]\nlow_latency = 1\n", "low_latency is true or false"), "low latency is a switch");
        check(error_has("[display]\nsmaa = on\n", "smaa is true or false") && error_has("[display]\nfsr = yes\n", "fsr is true or false"),
              "SMAA and FSR are switches");
        check(error_has("[display]\nsharpness = 101\n", "from 0 to 100") && error_has("[display]\nsharpness = sharp\n", "from 0 to 100"),
              "sharpness out of range");
        check(mkdd::parse_settings("[display]\nsmaa = true\nfsr = true\nsharpness = 0\n", s, e) && s.smaa && s.fsr && s.sharpness == 0,
              "SMAA, FSR and its sharpness");
        const host::Picture p = mkdd::picture_of(s);
        using mkdd::PadStyle;
        const auto shown = [](uint32_t bit, PadStyle style) { return std::string(mkdd::pad_label(bit, style)); };
        check(shown(host::kPadX, PadStyle::playstation) == "Square" && shown(host::kPadX, PadStyle::nintendo) == "B" && shown(host::kPadRB, PadStyle::gamecube) == "Z" &&
                  shown(host::kPadX, PadStyle::xbox) == "Pad X" && shown(host::kPadUp, PadStyle::playstation) == "Pad Up", "a pad's inputs by what is printed on it");
        check(p.smaa && p.fsr && p.sharpness == 0.0f && p.low_latency == s.low_latency && p.vsync, "and the display is told");
    }
    check(error_has("[display]\nlook = vhs\n", "look is plain or crt"), "an unknown look");
    check(error_has("[display]\nbrightness = 40\n", "from 50 to 150") && error_has("[display]\ncolour_aid = red\n", "protan"), "the picture's colours out of range");
    check(error_has("[display]\nscanlines = 101\n", "from 0 to 100") && error_has("[display]\nmask = 101\n", "from 0 to 100"),
          "scanlines and mask out of range");
    check(error_has("[display]\nscaling = zoom\n", "scaling is integer, fit or stretch"), "an unknown scaling");
    check(error_has("[display]\ninternal_scale = 2\n", "[display] has no 'internal_scale'"), "a key that isn't one is named");
    check(error_has("[display]\nvsync = true\nVSYNC = false\n", "set twice"), "duplicate scalar settings rejected");
    check(error_of("\xEF\xBB\xBF[display]\nrender_resolution = AUTO\n").empty(), "BOM and case-insensitive auto");
    {
        const std::string previous = std::setlocale(LC_CTYPE, nullptr);
        for (const char* locale : {"Turkish_Turkey.1254", "tr_TR.ISO8859-9", "tr_TR.UTF-8"}) {
            if (!std::setlocale(LC_CTYPE, locale)) continue;
            mkdd::Settings turkish;
            std::string why;
            check(mkdd::parse_settings("[DISPLAY]\nHUD = MIDDLE\n[CONSOLE]\nLANGUAGE = ITALIAN\n", turkish, why) &&
                      turkish.hud == mkdd::Hud::middle && turkish.language == 4,
                  "ASCII settings grammar is independent of the Turkish host locale");
            break;
        }
        std::setlocale(LC_CTYPE, previous.c_str());
    }

    // [sound]
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[sound]\nvolume = 65\nmute_unfocused = true\noutput = surround\ndevice = Speakers (USB Audio #2)\n", s, e) &&
                  s.volume == 65 && s.mute_unfocused && s.sound_output == host::SoundOutput::surround && s.sound_device == "Speakers (USB Audio",
              "volume, muting, output; without quotes a # starts a comment, in a value too");
        check(mkdd::parse_settings("[sound]\ndevice = \"Speakers (USB Audio #2)\"   # the second one\n[display]\nmonitor = \"  LG \"\"27\"\" #1 \"\n", s, e) &&
                  s.sound_device == "Speakers (USB Audio #2)" && s.monitor == "  LG \"27\" #1 ",
              "in double quotes a value keeps its #, its spaces, and a quote written twice");
        check(mkdd::parse_settings("[display]\ngpu = \"\"\nmonitor = \"plain\"\nvsync = \"false\" # quoted anything\n[player2]\na = \"key:#, pad:B\"\n", s, e) &&
                  s.gpu.empty() && s.monitor == "plain" && !s.vsync && s.players[1].controls[mkdd::kCtlA].size() == 2 &&
                  s.players[1].controls[mkdd::kCtlA][0].key == "#",
              "any value may be quoted: an empty one, a switch, a list with the # key");
        check(mkdd::parse_settings("# device = \"x\n[sound] # volume = 3\n  # [display]\nvolume = 7 # = \"\n", s, e) && s.volume == 7,
              "comments with quotes and equals signs in them are comments");
        check(mkdd::parse_settings("[sound]\noutput = device\n", s, e) && s.sound_output == host::SoundOutput::device &&
                  mkdd::parse_settings("[sound]\noutput = stereo\n", s, e) && s.sound_output == host::SoundOutput::stereo,
              "the other outputs");
    }
    check(error_has("[sound]\nvolume = 101\n", "from 0 to 100") && error_has("[sound]\nvolume = loud\n", "from 0 to 100"), "volume range");
    check(error_has("[sound]\noutput = 7.1\n", "output is stereo, surround or device"), "an unknown output");
    check(error_has("[sound]\nbalance = 101\n", "from -100") && error_has("[sound]\nbalance = left\n", "from -100"), "the balance is a number in its range");
    {
        const std::string oversized(128, '9');
        std::vector<std::string> errors;
        const auto recovered = mkdd::parse_settings_keeping_going(
            "[display]\nwindow_x = -" + oversized + "\nwindow_y = 32767\n[sound]\nbalance = " + oversized +
                "\nvolume = 73\n[network]\nport = " + oversized + "\nport = 65535\n", errors);
        check(errors.size() == 3 && recovered.window_x == mkdd::kWindowCentered && recovered.window_y == 32767 &&
                  recovered.balance == 0 && recovered.volume == 73 && recovered.lan_port == 65535,
              "oversized numeric settings are reported and the remaining settings are recovered");
    }
    check(error_has("[sound]\nmute_unfocused = sometimes\n", "true or false"), "muting is a switch");
    check(error_has("[sound]\nbass = 3\n", "[sound] has no 'bass'"), "an unknown sound setting");
    {
        mkdd::Settings s;
        std::string e;
        check(s.sound_latency_ms == 40 && mkdd::parse_settings("[sound]\nlatency = 12\n", s, e) && s.sound_latency_ms == 12,
              "sound latency: 40 ms by default (as before the setting), any from 10");
    }
    check(error_has("[sound]\nlatency = 9\n", "from 10 to 200") && error_has("[sound]\nlatency = 201\n", "from 10 to 200"), "sound latency's range");
    check(error_of("[sound]\ndevice = \"Speakers #2\n").rfind("line 2: a value that opens with a quote needs its closing quote", 0) == 0 &&
              error_has("[sound]\ndevice = \"a\"\"\n", "closing quote"),
          "a quote left open is an error, not a guess");
    check(error_has("[sound]\ndevice = \"Speakers\" 2\n", "unexpected text after the closing quote"), "text after a closing quote");

    // [controls]
    check(error_has("[controls]\nstick_threshold = 0\n", "from 5 to 95") && error_has("[controls]\ntrigger_threshold = 96\n", "from 5 to 95"),
          "threshold ranges");
    {
        mkdd::Settings s;
        s.scale = 4, s.msaa = 8, s.frame_rate = mkdd::FrameRate::original, s.fsr3_frame_generation = true, s.low_latency = false;
        const mkdd::FrameRate rate = s.frame_rate;
        mkdd::least_delay(s);
        check(s.frame_rate == rate && !s.fsr3_frame_generation && !s.vsync && s.low_latency && s.scale == 4 && s.msaa == 8,
              "settings: the least delay is without vsync, the frame rate and the look kept");
    }
    {
        mkdd::Settings s;
        std::string e;
        check(s.disc_speed == 1 && mkdd::parse_settings("[console]\ndisc_speed = 4x\n", s, e) && s.disc_speed == 4 &&
                  mkdd::settings_text(s).find("disc_speed = 4x\n") != std::string::npos && error_has("[console]\ndisc_speed = 3x\n", "instant"),
              "settings: the drive's speed is the console's unless asked, and only the speeds offered are taken");
    }
    check(error_has("[controls]\nstick_deadzone = 51\n", "from 0 to 50") && error_has("[controls]\nrumble_strength = 101\n", "from 0 to 100"),
          "dead zone and rumble strength ranges");
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[controls]\nstick_deadzone = 0\nstick_threshold = 20\ntrigger_threshold = 95\nrumble_strength = 0\n", s, e) &&
                  s.stick_deadzone == 0 && s.stick_threshold == 20 && s.trigger_threshold == 95 && s.rumble_strength == 0,
              "and their ends");
    }

    // [console]
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[console]\nlanguage = English\nsound = mono\nprogressive = false\n", s, e) && s.language == 0 &&
                  s.sound == 0 && !s.progressive,
              "the console's settings");
    }
    {
        mkdd::Settings s, back;
        std::string e;
        check(d.lod_bias == 0 && mkdd::settings_text(d).find("\ntexture_lod_bias = 0\n") != std::string::npos, "no LOD bias by default");
        check(mkdd::parse_settings("[display]\ntexture_lod_bias = -0.75\n", s, e) && s.lod_bias == -3 &&
                  mkdd::parse_settings(mkdd::settings_text(s), back, e) && back.lod_bias == -3 &&
                  mkdd::settings_text(s).find("\ntexture_lod_bias = -0.75\n") != std::string::npos,
              "texture_lod_bias reads in quarters, and reads back as written");
        check(mkdd::parse_settings("[display]\ntexture_lod_bias = 2\n", s, e) && s.lod_bias == 8, "a whole number of levels");
        for (const char* bad : {"0.3", "2.25", "-3", "x", "nan", "", "inf", "0x0.4", "1e0", "-", ".", "0.5.5", "1 2", "0.250000000000000000001"})
            check(error_has(std::string("[display]\ntexture_lod_bias = ") + bad + "\n", "in quarters"), std::string("a LOD bias out of range, between quarters or not a decimal: ") + bad);
        for (const auto& [given, quarters] : std::initializer_list<std::pair<const char*, int>>{
                 {"+0.25", 1}, {".75", 3}, {"-1.50", -6}, {"0,5", 2}, {"-0", 0}, {"2.000", 8}, {"-2", -8}})
            check(mkdd::parse_settings(std::string("[display]\ntexture_lod_bias = ") + given + "\n", s, e) && s.lod_bias == quarters,
                  std::string("texture_lod_bias = ") + given);
        // In a locale whose decimal point is a comma (the C library's, set by a library or a
        // launcher), the file is still written and read with a point.
        for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "German_Germany.1252", "fr_FR.UTF-8"}) {
            if (!std::setlocale(LC_NUMERIC, name)) continue;
            s = d, s.lod_bias = -3;
            check(mkdd::settings_text(s).find("\ntexture_lod_bias = -0.75\n") != std::string::npos &&
                      mkdd::parse_settings(mkdd::settings_text(s), back, e) && back.lod_bias == -3,
                  std::string("texture_lod_bias written and read with a point in locale ") + name);
            std::setlocale(LC_NUMERIC, "C");
            break;
        }
    }
    check(error_has("[console]\nlanguage = dutch\n", "language is english, german"), "a language no release of the game has");
    {
        mkdd::Settings s, back;
        std::string e;
        check(mkdd::parse_settings("[console]\nlanguage = Italian\npal60 = true\n", s, e) && s.language == 4 && s.eu_rgb60 &&
                  mkdd::parse_settings(mkdd::settings_text(s), back, e) && back.language == 4 && back.eu_rgb60 &&
                  mkdd::settings_text(s).find("\nlanguage = italian\n") != std::string::npos,
              "the European disc's languages and its 60 Hz read, and read back as written");
    }
    check(error_has("[console]\nlanguage = 1\n", "language is english"), "nor a number for one");
    check(error_has("[console]\nsound = surround\n", "sound is mono or stereo"), "the console's sound is mono or stereo");
    check(error_has("[console]\nprogressive = 480p\n", "progressive is true or false"), "progressive scan is a switch");
    {
        // The cable is the hardware and progressive the SRAM flag: each on its own.
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[console]\nprogressive = false\n", s, e) && !s.progressive && s.component_cable,
              "progressive off leaves the cable plugged in");
        check(mkdd::parse_settings("[console]\ncomponent_cable = false\n", s, e) && !s.component_cable && s.progressive,
              "no cable leaves the saved progressive flag as it is");
        mkdd::Settings back;
        check(mkdd::parse_settings(mkdd::settings_text(s), back, e) && !back.component_cable && back.progressive,
              "both read back as written");
    }
    check(error_has("[console]\ncomponent_cable = yes\n", "component_cable is true or false"), "the cable is a switch");
    {
        // The reset button: a list of inputs, as a player's control.
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[controls]\nreset = key:Backspace, pad:Back\n", s, e) && s.reset.size() == 2 &&
                  s.reset[0] == Binding{Binding::kKey, 0, "Backspace"} && s.reset[1] == Binding{Binding::kPad, host::kPadBack, {}},
              "the reset button takes a key and a pad's button");
        check(mkdd::parse_settings("[controls]\nreset =\n", s, e) && s.reset.empty(), "an empty list leaves it unbound");
        check(error_has("[controls]\nreset = key:F1\n", "kept for the program"), "not on a key the program keeps");
        check(error_has("[controls]\nreset = pad:Select\n", "isn't a pad input"), "an unknown pad input is named");
        check(error_has("[controls]\nreset = Backspace\n", "isn't an input"), "an input needs its kind");
        mkdd::Settings back;
        check(mkdd::parse_settings(mkdd::settings_text(s), back, e) && back.reset.empty(), "unbound reads back unbound");
    }
    check(error_has("[console]\nwidescreen = true\n", "[console] has no 'widescreen'"), "the GameCube has no widescreen setting");
    {
        // [network]: LAN play, off by default; and a player's device.
        mkdd::Settings s;
        std::string e;
        check(!s.lan && s.lan_port == 26510 && s.lan_multicast && s.lan_peers.empty() && !s.players[0].wheel,
              "LAN play is off by default and every port holds a controller");
        check(mkdd::parse_settings("[network]\nlan = true\nport = 30000\nmulticast = false\npeers = \"10.0.0.2, box:30001\"\n[player2]\ndevice = wheel\n", s, e) &&
                  s.lan && s.lan_port == 30000 && !s.lan_multicast && s.lan_peers == "10.0.0.2, box:30001" && s.players[1].wheel && !s.players[0].wheel,
              "the adapter, its port, the group and the peers; a player's wheel");
        mkdd::Settings back;
        check(mkdd::parse_settings(mkdd::settings_text(s), back, e) && back.lan && back.lan_port == 30000 && !back.lan_multicast &&
                  back.lan_peers == s.lan_peers && back.players[1].wheel && !back.players[2].wheel,
              "they read back as written");
        check(error_has("[network]\nport = 80\n", "port is a whole number from 1024 to 65535"), "a port below 1024 is refused");
        check(error_has("[network]\nport = 70000\n", "port is a whole number"), "and one past 65535");
        check(error_has("[network]\npeers = host:0\n", "no port from 1 to 65535"), "a peer's port is checked");
        check(error_has("[network]\nbridge = on\n", "[network] has no 'bridge'"), "an unknown network setting is named");
        check(error_has("[player1]\ndevice = bongos\n", "device is controller or wheel"), "a device is a controller or the wheel");
    }

    // The file's shape.
    check(error_of("scale = 2\n").rfind("line 1: 'scale' comes before any [section]", 0) == 0, "a setting outside a section");
    check(error_of("[audio]\n").rfind("line 1: there's no section [audio]", 0) == 0, "an unknown section");
    check(error_has("[display\n", "a section is written [name]"), "a section left open");
    {
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[display]\nlow_end_gpu = on\n", s, e) && s.low_end_gpu == mkdd::LowEndGpu::on && mkdd::low_end_in_effect(s, false),
              "low_end_gpu = on, whatever the device");
        check(mkdd::parse_settings("[display]\nlow_end_gpu = auto\n", s, e) && mkdd::low_end_in_effect(s, true) && !mkdd::low_end_in_effect(s, false),
              "low_end_gpu = auto follows the device");
        s = {}, s.low_latency = true;
        check(mkdd::quick_screen(s, false) && !mkdd::quick_screen(s, true), "a low-end GPU isn't given a 120 Hz screen for 60 frames a second");
        s.low_end_gpu = mkdd::LowEndGpu::off;
        check(mkdd::quick_screen(s, true), "... unless the player says that it is none");
        s.low_latency = false;
        check(!mkdd::quick_screen(s, false), "... nor is any without low latency");
        check(error_has("[display]\nlow_end_gpu = maybe\n", "low_end_gpu is auto, on or off"), "low_end_gpu's choices");
    }
    check(error_has("[display]\nfullscreen\n", "expected name = value"), "a line that isn't a setting");
    {
        mkdd::Settings s = d;
        s.fullscreen = true, s.monitor = "\"Odd\" #1 monitor ", s.aspect_w = 64, s.aspect_h = 27, s.hud = mkdd::Hud::stretched;
        s.hud_placement = mkdd::HudPlacement::custom, s.hud_inset_x = 7, s.hud_inset_y = 9;
        s.speedometer = mkdd::Speedometer::mph, s.show_inputs = true, s.camera_view = 125, s.lap_times = true, s.mods = false, s.whole_karts = true;
        s.hud_size = 65, s.hud_hidden = s.soft_bars = s.skip_opening = true, s.key_ramp_ms = 150, s.tilt_full = 20;
        s.music_volume = 30, s.effects_volume = 0, s.voices_volume = 55;
        s.scaling = host::Scaling::integer, s.smooth = false, s.smaa = true, s.fsr = true, s.sharpness = 35, s.look = host::Look::crt;
        s.fsr3 = mkdd::Fsr3::balanced, s.fsr3_frame_generation = true;
        s.brightness = 50, s.contrast = 150, s.gamma = 200, s.saturation = 0, s.colour_aid = 3, s.colour_aid_strength = 40;
        s.scanlines = 80, s.mask = 0, s.scale = 5, s.anisotropy = 8, s.draw_distance = 16, s.low_end_gpu = mkdd::LowEndGpu::off, s.msaa = 8, s.true_color = false, s.vsync = false;
        s.frame_rate = mkdd::FrameRate::unlimited, s.menu_scale = 125, s.menu_language = "pt", s.low_latency = false, s.gpu = "AMD Radeon RX 6600", s.performance_overlay = true;
        s.match_refresh = false, s.variable_refresh = true;
        s.texture_dump = true, s.texture_load = false;
        s.window_width = 1600, s.window_height = 900, s.window_x = -1200, s.window_y = 40, s.window_maximized = true;
        s.pause_unfocused = true, s.pause_asleep = false, s.pause_on_disconnect = true;
        s.touch = mkdd::TouchControls::on, s.touch_size = 140, s.touch_opacity = 35, s.touch_places = "Drift=0.9000,0.7500;Menu=1.0000,0.0000;";
        s.phone_rumble = s.muted = true, s.mono = true, s.balance = -35, s.night = true, s.mute = {{Binding::kKey, 0, "M"}, {Binding::kPad, host::kPadGuide, {}}};
        s.volume = 65, s.mute_unfocused = true, s.sound_output = host::SoundOutput::device, s.sound_device = "Speakers (Realtek Audio) #2";
        s.sound_latency_ms = 15;
        s.stick_deadzone = 5, s.stick_threshold = 20, s.trigger_threshold = 30, s.rumble_strength = 45;
        s.lod_bias = -3;
        s.keep_speed = false, s.overlay_short = true, s.stick_range = 80, s.stick_curve = 35;
        for (unsigned h = 0; h < mkdd::kHotkeyCount; ++h) s.hotkeys[h] = {{Binding::kKey, 0, "F" + std::to_string(13 + h)}, {Binding::kPad, host::kPadGuide, {}}};
        for (unsigned p = 0; p < mkdd::kPlayers; ++p) s.players[p].rumble_strength = 20 + p, s.players[p].more_dead_zone = 5 + p;
        for (unsigned p = 0; p < mkdd::kPlayers; ++p) {  // every control of every player away from its default
            s.players[p].rumble = false;
            s.players[p].wheel = true;
            for (unsigned c = 0; c < mkdd::kControlCount; ++c) s.players[p].controls[c] = {{Binding::kKey, 0, "Keypad " + std::to_string(100 * p + c)}};
        }
        s.players[2].controller = "guid:n:70616433:0";
        s.players[0].controller = "guid:n:70616431:0", s.players[1].controller = "guid:n:70616432:0", s.players[3].controller = "none";
        s.players[2].rumble = false;
        s.players[0].controls[mkdd::kCtlR] = {{Binding::kPad, host::kPadRB, {}}, {Binding::kKey, 0, "Left Shift"}};
        s.players[3].controls[mkdd::kCtlCUp] = {{Binding::kMouse, 0, {}}, {Binding::kPad, host::kPadRSDown, {}}, {Binding::kPad, host::kPadP3, {}}, {Binding::kPad, host::kPadTouchpad, {}}, {Binding::kKey, 0, "#"}};
        s.players[3].controller = "guid:n:23#:0", s.gpu = " #GPU";
        s.players[2].controls[mkdd::kCtlStart].clear();
        s.sound = 0, s.progressive = false, s.component_cable = false, s.eu_rgb60 = true, s.disc_speed = 0, s.language = 1;
        for (mkdd::Player& pl : s.players) pl.dpad_steers = pl.accelerates = pl.tilt_steers = true;
        s.reset = {{Binding::kKey, 0, "Right Ctrl"}, {Binding::kPad, host::kPadGuide, {}}, {Binding::kMouse, 0, {}}};
        s.lan = true, s.lan_port = 40000, s.lan_multicast = false, s.lan_peers = "10.0.0.9 #2:40001";
        mkdd::Settings back;
        std::string e;
        check(mkdd::parse_settings(mkdd::settings_text(s), back, e) && same(back, s), "every setting reads back as written");
        // ... every one: each key the file has is written otherwise for s than for the defaults (a key
        // added to the file and not to s above would read back unchecked).
        const auto keys = [](const std::string& text) {
            std::map<std::string, std::string> out;
            std::string section;
            std::istringstream in(text);
            for (std::string l; std::getline(in, l);) {
                if (l.empty() || l[0] == '#') continue;
                if (l[0] == '[') section = l;
                else if (const size_t eq = l.find(" ="); eq != std::string::npos) out[section + l.substr(0, eq)] = l.substr(eq);
            }
            return out;
        };
        const auto written = keys(mkdd::settings_text(s)), defaults = keys(mkdd::settings_text(d));
        std::string unchanged;
        for (const auto& [key, value] : defaults)
            if (!written.contains(key) || written.at(key) == value) unchanged += " " + key;
        check(!defaults.empty() && unchanged.empty(), ("every key of the file is in that check (unchanged:" + unchanged + ")").c_str());
        check(mkdd::settings_text(back) == mkdd::settings_text(s), "and every one is written back as it was read");
    }
    {   // Another player's buttons taken over (the menu's Controls page).
        mkdd::Settings s;
        s.players[0].controls[mkdd::kCtlA] = {{Binding::kPad, host::kPadB, {}}, {Binding::kKey, 0, "X"}};
        s.players[0].dpad_steers = true;
        s.players[1].controls[mkdd::kCtlA] = {{Binding::kPad, host::kPadA, {}}, {Binding::kKey, 0, "Q"}};
        mkdd::copy_buttons(s, 0, 1);
        check(s.players[1].controls[mkdd::kCtlA] == std::vector<Binding>{{Binding::kKey, 0, "Q"}, {Binding::kPad, host::kPadB, {}}} && s.players[1].dpad_steers,
              "another player's buttons are taken over, this one's keys kept and that one's not");
        check(mkdd::good_aspect(4, 3) && mkdd::good_aspect(4, 1) && mkdd::good_aspect(37, 18) && !mkdd::good_aspect(1, 1) && !mkdd::good_aspect(5, 1) && !mkdd::good_aspect(0, 9),
              "a shape typed in is one the settings file takes");
    }
    {
        // Names from drivers can end in a tab: quoted, so reading doesn't trim it (found by fuzzing).
        mkdd::Settings s = mkdd::default_settings(), back;
        s.sound_device = "\tUSB Audio\t", s.monitor = "Dell\v";
        std::string e;
        check(mkdd::parse_settings(mkdd::settings_text(s), back, e) && back.sound_device == s.sound_device && back.monitor == s.monitor,
              "white space other than a space at a name's ends reads back");
    }
    {
        using qilin::rt::parse_finite_real;
        using qilin::rt::parse_integer;
        check(parse_integer<int>(" +8\t") == 8 && parse_integer<int>("-10") == -10 &&
                  !parse_integer<int>("8frames") && !parse_integer<int>("99999999999999999999"),
              "runtime integers require a complete value within their type's range");
        check(parse_integer<uint32_t>("4294967295") == UINT32_MAX &&
                  !parse_integer<uint32_t>("4294967296") && !parse_integer<uint32_t>("-1"),
              "runtime unsigned indices preserve the maximum and reject overflow and negative values");
        check(parse_finite_real(" 59.94 ") == 59.94 && !parse_finite_real("nan") &&
                  !parse_finite_real("inf") && !parse_finite_real("60Hz") && !parse_finite_real("1e999"),
              "runtime timing overrides accept only complete, finite values");
    }
    {
        // The data folder's file: written with the defaults, then kept.
        // (Named outside the code page, as a Japanese or accented user name makes
        // %LOCALAPPDATA%; this test has no UTF-8 manifest.)
        std::filesystem::path dir = std::filesystem::temp_directory_path() / u8"mkdd_settings_test_設定_Ærø";
        dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
        std::filesystem::remove_all(qilin::rt::storage_path(dir));
        std::filesystem::create_directories(dir);
        {
            std::string bytes = "old";
            check(!qilin::rt::read_file(dir, bytes) && bytes == "old",
                  "a read failure preserves the output string");
            const auto test_file = dir / "read-test";
            { std::ofstream(test_file, std::ios::binary); }
            check(qilin::rt::read_file(test_file, bytes) && bytes.empty(), "an empty file reads successfully");
            const std::string input = std::string(8192, 'x') + '\0' + "after the first blocks";
            { std::ofstream(test_file, std::ios::binary) << input; }
            check(qilin::rt::read_file(test_file, bytes) && bytes == input,
                  "reading past full blocks preserves all binary content");
        }
        {
            std::array<uint8_t, 36> rgba{};
            rgba[16] = 0x11;
            rgba[17] = 0x22;
            rgba[18] = 0x33;
            rgba[19] = 0x44;
            const auto image = dir / u8"capture_画像.ppm";
            std::string ppm;
            check(qilin::rt::write_ppm(image, rgba, 3, 3, 1, 1) && qilin::rt::read_file(image, ppm) &&
                      ppm == "P6\n1 1\n255\n\x11\x22\x33",
                  "PPM output writes the centered RGB pixels to a Unicode path");
            check(!qilin::rt::write_ppm(image, {}, 3, 3, 1, 1) &&
                      !qilin::rt::write_ppm(image, rgba, 3, 3, 4, 1) && qilin::rt::read_file(image, ppm) &&
                      ppm == "P6\n1 1\n255\n\x11\x22\x33",
                  "invalid readbacks and crops leave existing captures intact");
            check(!qilin::rt::write_ppm(dir, rgba, 3, 3, 1, 1) && std::filesystem::is_directory(dir),
                  "a failed PPM replacement is reported to the caller");
            const auto dump_frame = dir / "frame-with-an-existing-name.ppm";
            check(qilin::rt::write_new_ppm(dump_frame, rgba, 3, 3, 1, 1), "a frame dump can publish a new PPM");
            rgba[16] = 0x99;
            check(!qilin::rt::write_new_ppm(dump_frame, rgba, 3, 3, 1, 1) &&
                      qilin::rt::read_file(dump_frame, ppm) && ppm == "P6\n1 1\n255\n\x11\x22\x33",
                  "a frame dump cannot overwrite a file that claims its destination");
#if defined(_WIN32)
            std::filesystem::path long_root(std::wstring(L"\\\\?\\") + std::filesystem::absolute(dir).make_preferred().native());
            long_root /= L"capture-output";
            std::filesystem::path dump = long_root;
            for (int part = 0; part < 3; ++part) dump /= std::wstring(180, L'\u753b');
            std::filesystem::create_directories(dump);
            const bool env_set = _wputenv_s(L"QILIN_PPM_TEST_DIR", dump.c_str()) == 0;
            const auto from_environment = qilin::rt::environment_path("QILIN_PPM_TEST_DIR");
            check(env_set && from_environment == dump &&
                      qilin::rt::write_ppm(from_environment / "frame00001.ppm", rgba, 3, 3, 1, 1) &&
                      std::filesystem::exists(dump / "frame00001.ppm"),
                  "offscreen captures preserve long Unicode environment paths");
            _wputenv_s(L"QILIN_PPM_TEST_DIR", L"");
            std::filesystem::remove_all(long_root);
#endif
        }
        const mkdd::Settings s = mkdd::load_settings(dir);
        check(same(s, d) && s.first_start && !mkdd::load_settings(dir).first_start && std::filesystem::exists(dir / "mkdd.ini"), "a missing mkdd.ini is written with the defaults");
        mkdd::Settings changed = s;
        changed.look = host::Look::crt;
        changed.players[1].controls[mkdd::kCtlA] = {{Binding::kKey, 0, "Q"}};
        const mkdd::Settings again = mkdd::save_settings(dir, changed) ? mkdd::load_settings(dir) : s;
        {   // The last good copy, for a file a power cut emptied; a file the player removed is still the defaults.
            const auto waited = [] { qilin::host::file_writes().wait(); };
            waited();
            check(std::filesystem::exists(dir / "mkdd.ini.good"), "a file that read whole is kept as the last good one");
            const std::string whole = mkdd::settings_text(changed);
            const std::string holed = whole.substr(0, 4096) + std::string(whole.size() - 4096, '\0'), cut = whole.substr(0, whole.find("[player1]") - 7);
            for (const std::string& left : {std::string(), std::string(4096, '\0'), std::string("\r\n"), holed, cut}) {
                check(qilin::rt::write_file_atomically(dir / "mkdd.ini", left), "an emptied file");
                std::vector<std::string> told;
                check(same(mkdd::load_settings(dir, &told), changed) && told.size() == 1 && same(mkdd::load_settings(dir), changed),
                      "an emptied or cut mkdd.ini is read from its last good copy, and written back");
                waited();
            }
            {   // A file that is something else, as large as one is read: the start doesn't wait on it for long.
                const std::filesystem::path other = dir / "junk";
                std::filesystem::create_directories(other);
                std::string junk;
                while (junk.size() < qilin::settings_io::max_settings_bytes - 8) junk += "x\n";
                check(qilin::rt::write_file_atomically(other / "mkdd.ini", junk), "a file of half a million lines");
                const auto began = std::chrono::steady_clock::now();
                std::vector<std::string> told;
                const mkdd::Settings s2 = mkdd::load_settings(other, &told);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
                std::printf("half a million bad lines: %.0f ms\n", ms);
                check(same(s2, mkdd::default_settings()) && told.size() <= 6 && ms < 5000, "a huge file of nothing: the defaults, soon");
            }
        }
        {   // A first start that can't keep its settings (a file stands where the data folder goes): said, with the place.
            check(qilin::rt::write_file_atomically(dir / "not a folder", "x"), "a file in the folder's place");
            std::vector<std::string> told;
            const mkdd::Settings s2 = mkdd::load_settings(dir / "not a folder", &told);
            check(same(s2, mkdd::default_settings()) && told.size() == 1 && told[0].contains("mkdd.ini"), "settings that can't be written are said at the start");
        }
        {
            const auto profile = dir / "save-recovery";
            std::filesystem::create_directories(profile);
            const auto live = profile / "mkdd.ini";
            const auto good = profile / "mkdd.ini.good";
            const auto damaged = profile / "mkdd.ini.damaged";
            const std::string loaded = "[sound]\nvolume = 12\n";
            check(qilin::rt::write_file_atomically(live, loaded), "startup recovery fixture has existing settings");
            auto& worker = qilin::host::file_writes();
            std::promise<void> release;
            worker.post([ready = release.get_future().share()]() -> std::string { ready.wait(); return {}; });
            auto newest = mkdd::load_settings(profile);
            check(newest.volume == 12, "startup reads the existing settings while its checkpoint waits");
            newest.volume = 43;
            const bool saved = mkdd::save_settings(profile, newest);
            release.set_value();
            std::string kept;
            check(saved && worker.wait() && qilin::rt::read_file(good, kept) && kept == mkdd::settings_text(newest),
                  "a save updates the recovery copy and a delayed startup checkpoint cannot replace it");

            const std::string bom_only = "\xEF\xBB\xBF";
            const std::string wide_blank("\xFF\xFE \0\r\0", 6);
            check(qilin::rt::write_file_atomically(damaged, "earlier damage"), "an earlier damaged copy exists");
            int version = 1;
            for (const auto& blank : {bom_only, wide_blank}) {
                check(qilin::rt::write_file_atomically(live, blank), "a blank encoding-marked file is written");
                std::vector<std::string> told;
                check(same(mkdd::load_settings(profile, &told), newest) && told.size() == 1 &&
                          qilin::rt::read_file(damaged, kept) && kept == "earlier damage" &&
                          qilin::rt::read_file(profile / ("mkdd.ini.damaged." + std::to_string(version++)), kept) && kept == blank &&
                          qilin::rt::read_file(live, kept) && kept == mkdd::settings_text(newest),
                      "recovery keeps the exact blank file and earlier backups while restoring the latest settings");
            }

            std::string no_final_newline = mkdd::settings_text(newest);
            no_final_newline.pop_back();
            std::vector<std::string> told;
            check(qilin::rt::write_file_atomically(live, no_final_newline) &&
                      same(mkdd::load_settings(profile, &told), newest) && told.empty() && worker.wait(),
                  "a complete settings file without its final newline is accepted as an edit");

            const std::string oversized(qilin::settings_io::max_settings_bytes + 1, 'x');
            check(qilin::rt::write_file_atomically(live, oversized), "an oversized settings file is written");
            const auto fallback = mkdd::load_settings(profile, &told);
            check(same(fallback, newest) && !fallback.save_allowed && told.size() == 1 &&
                      told[0].find("last good copy") != std::string::npos && !mkdd::save_settings(profile, newest) &&
                      qilin::rt::read_file(live, kept) && kept == oversized,
                  "an oversized live file stays intact while the game uses the last good copy with saving disabled");

            std::promise<bool> ordered_save;
            auto result = ordered_save.get_future();
            worker.post([&profile, &newest, &ordered_save]() -> std::string {
                std::string why;
                const bool written = mkdd::save_settings_after_others(profile, newest, &why);
                ordered_save.set_value(!written && why == "the previous file writes have not finished");
                return {};
            });
            check(result.get() && worker.wait(), "a save requested behind the running worker refuses to jump the queue");
        }
        {   // The menu's words.
            mkdd::speak("de_AT.UTF-8");
            {   // What other parts say with names and numbers in it, from those parts themselves.
                std::vector<std::string> peers;
                std::string why;
                check(!mkdd::lan::parse_peers("fe80::1", peers, why) && mkdd::reason(why).starts_with("fe80::1 ist eine IPv6-Adresse"), "a peer's mistake is said in the player's language");
                check(!mkdd::lan::parse_peers("bob:0", peers, why) && mkdd::reason(why) == "nach dem Doppelpunkt von bob:0 steht kein Port von 1 bis 65535", "... with the name that was typed");
                check(mkdd::reason("UDP port 26510 can't be used: in use; the peer bob can't be found") == "UDP-Port 26510 ist nicht zu benutzen: in use; der Computer bob ist nicht zu finden",
                      "several reasons are each said so");
                check(mkdd::reason("00:09:BF:01:02:03: 5 frames sent, 4 received, 3 given to the game, 1 dropped. It is on no network: UDP port 1 can't be used: x") ==
                          "00:09:BF:01:02:03: 5 Pakete gesendet, 4 empfangen, 3 ans Spiel gegeben, 1 verworfen. Verbindung: kein Netzwerk: UDP-Port 1 ist nicht zu benutzen: x",
                      "... one inside another too");
                check(mkdd::reason("something new") == "something new" && mkdd::reason("") == "" && mkdd::reason("it can't be read") == "sie lässt sich nicht lesen", "a reason without a line stays as it is");
            }
            check(mkdd::spoken() == "de" && std::string(mkdd::tr("Close (Esc)")) == "Schließen (Esc)" && std::string(mkdd::tr("no such text")) == "no such text" &&
                      std::string(mkdd::label("Add##reset")) == "Hinzufügen###Add##reset" && std::string(mkdd::label("##hint")) == "##hint" &&
                      mkdd::filled("Deleted {0} from card {1}.", "{1}", "B") == "{1} von Karte B gelöscht.",
                  "the menu in German");
            // What a phone's player reads as the game stops: why, how to send the log, and the log's line.
            const std::string line = "Vulkan: vkCreateDevice failed with VK_ERROR_UNKNOWN (-13)", refused = mkdd::stop_text(line);
            check(refused.find("Grafiktreiber") != std::string::npos && refused.find("Fehlerprotokoll speichern") != std::string::npos && refused.ends_with(line) &&
                      mkdd::stop_kind("Vulkan: vkAllocateMemory (an image) failed with VK_ERROR_OUT_OF_DEVICE_MEMORY (-2): out of memory") == mkdd::StopKind::memory &&
                      mkdd::stop_kind("Vulkan: vkQueueSubmit2 failed with VK_ERROR_DEVICE_LOST (-4)") == mkdd::StopKind::graphics_lost &&
                      mkdd::stop_kind("no replacement yet for 80001234") == mkdd::StopKind::other,
                  "a game that stops on a phone says why in the player's language");
            for (const char* other : {"ja", "d", "", "deu", "auto"}) {
                mkdd::speak(other);
                check(mkdd::spoken() == "en" && std::string(mkdd::tr("Add")) == "Add" && std::string(mkdd::label("Add")) == "Add###Add" &&
                          std::string(mkdd::label("Add##reset")) == "Add###Add##reset",
                      "English keeps the same widget identifiers as the translated labels");
            }
        }
#if defined(_WIN32)
        {
            const auto deep = dir / std::string(135, 'a') / std::string(135, 'b');
            std::filesystem::create_directories(qilin::rt::storage_path(deep));
            check(mkdd::save_settings(deep, changed) && same(mkdd::load_settings(deep), changed),
                  "settings can be saved and loaded at a long Windows path");
            const std::string invalid = "[sound]\nvolume = 33\nlatency = broken\n";
            check(qilin::rt::write_file_atomically(mkdd::settings_file(deep), invalid), "a damaged long-path settings fixture is written");
            const mkdd::Settings repaired = mkdd::load_settings(deep);
            std::string old;
            check(repaired.save_allowed && repaired.volume == 33 && repaired.sound_latency_ms == d.sound_latency_ms &&
                      qilin::rt::read_file(deep / "mkdd.ini.bad", old) && old == invalid &&
                      same(mkdd::load_settings(deep), repaired),
                  "repair keeps the original and good settings at a long path");
            qilin::host::file_writes().wait();  // (the last good copy's)
            std::filesystem::remove_all(qilin::rt::storage_path(deep));
        }
#endif
        check(again.look == host::Look::crt && same(again, changed), "saving, then loading, keeps a change");
        check(!std::filesystem::exists(dir / "mkdd.ini.tmp"), "the temporary file is gone");
        {
            const auto old_temporary = dir / "mkdd.ini.tmp";
            std::filesystem::create_directory(old_temporary);
            check(mkdd::save_settings(dir, changed) && std::filesystem::is_directory(old_temporary),
                  "saving uses a fresh temporary without consuming an existing .tmp path");
            std::filesystem::remove(old_temporary);
        }
        {
            // mkdd.ini held for a moment while it's replaced (a virus scanner or the search indexer reading
            // it, as they do a file just written; the C runtime's open doesn't share deletion, as theirs
            // don't): the save waits for it. (It failed at once.)
            auto held = std::make_unique<std::ifstream>(dir / "mkdd.ini", std::ios::binary);
            check(held->is_open(), "mkdd.ini is opened as a scanner would");
            std::thread release([&held] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                held.reset();
            });
            mkdd::Settings held_change = changed;
            held_change.volume = 37;
            const bool saved = mkdd::save_settings(dir, held_change);
            release.join();
            check(saved && mkdd::load_settings(dir).volume == 37 && !std::filesystem::exists(dir / "mkdd.ini.tmp"),
                  "a save over mkdd.ini held for a moment waits for it and is written");
            check(mkdd::save_settings(dir, changed), "(and the change before it is written back)");
        }
        {
            // Nothing changed: the file isn't written again.
            const auto old_time = std::filesystem::last_write_time(dir / "mkdd.ini") - std::chrono::hours(1);
            std::filesystem::last_write_time(dir / "mkdd.ini", old_time);
            const auto set_time = std::filesystem::last_write_time(dir / "mkdd.ini");
            check(mkdd::save_settings(dir, changed) && std::filesystem::last_write_time(dir / "mkdd.ini") == set_time,
                  "settings that didn't change aren't written again");
            // Edited by someone else since: that text is kept beside it.
            const std::string edit = "[sound]\nvolume = 12\n";
            { std::ofstream(dir / "mkdd.ini", std::ios::binary) << edit; }
            std::string kept;
            check(mkdd::save_settings(dir, changed) && qilin::rt::read_file(dir / "mkdd.ini.edited", kept) && kept == edit &&
                      same(mkdd::load_settings(dir), changed),
                  "an edit made while the game ran is kept beside the settings written over it");
            const std::string another_edit = "[sound]\nvolume = 64\n";
            check(qilin::rt::write_file_atomically(dir / "mkdd.ini", another_edit) && mkdd::save_settings(dir, changed) &&
                      qilin::rt::read_file(dir / "mkdd.ini.edited", kept) && kept == edit &&
                      qilin::rt::read_file(dir / "mkdd.ini.edited.1", kept) && kept == another_edit,
                  "successive external edits keep both versions");
            check(qilin::rt::write_file_atomically(dir / "mkdd.ini", another_edit) && mkdd::save_settings(dir, changed) &&
                      !std::filesystem::exists(dir / "mkdd.ini.edited.2"),
                  "repeating the same edit reuses its existing backup");
            // A link to a settings file kept elsewhere stays one.
            std::error_code ec;
            const auto elsewhere = dir / "elsewhere", linked = dir / "linked";
            std::filesystem::create_directories(elsewhere), std::filesystem::create_directories(linked);
            { std::ofstream(elsewhere / "kart.ini", std::ios::binary) << edit; }
            std::filesystem::create_symlink(elsewhere / "kart.ini", linked / "mkdd.ini", ec);
            if (!ec) {  // (Windows lets only some users make links)
                check(mkdd::load_settings(linked).volume == 12 && mkdd::save_settings(linked, changed) &&
                          std::filesystem::is_symlink(linked / "mkdd.ini") && qilin::rt::read_file(elsewhere / "kart.ini", kept) &&
                          kept == mkdd::settings_text(changed),
                      "a settings file that is a link is written where it points");
            }
        }
        {
            check(mkdd::changed_settings(d) == "none", "the defaults: nothing changed");
            mkdd::Settings own = d;
            own.volume = 40, own.sound_device = "Somebody's headphones";
            const std::string said = mkdd::changed_settings(own);
            check(said.find("sound.volume = 40") != std::string::npos && said.find("Somebody") == std::string::npos &&
                      said.find("sound.device = (set)") != std::string::npos,
                  "the changed settings, without a device's name");
        }
        {
            mkdd::Settings chosen = d;
            chosen.volume = 10, chosen.progressive = !d.progressive, chosen.lan_port = d.lan_port + 1;
            check(!mkdd::waits_for_start(d, d) && !mkdd::waits_for_start(chosen, d), "nothing waits for a start: what is used at once, what the game chose, a port with LAN play off");
            chosen = d, chosen.language = 2;
            check(mkdd::waits_for_start(chosen, d), "the game's language does");
            mkdd::Settings lan = d;
            lan.lan = true, chosen = lan, chosen.lan_peers = "10.0.0.2";
            auto modded = d;
            modded.mods = !modded.mods;
            check(mkdd::waits_for_start(modded, d), "the mods folder does");
            check(mkdd::waits_for_start(lan, d) && mkdd::waits_for_start(chosen, lan) && !mkdd::waits_for_start(lan, lan), "LAN play does, and its players");
        }
        // A folder nothing can be written in (here: "inside" a file): the defaults, and the game goes on.
        { std::ofstream(dir / "not-a-folder") << "x"; }
        std::vector<std::string> unwritable_notices;
        const mkdd::Settings unwritable = mkdd::load_settings(dir / "not-a-folder", &unwritable_notices);
        check(same(unwritable, d) && unwritable_notices.size() == 1,
              "a folder that can't be written uses the defaults and tells the player");
        check(!mkdd::save_settings(dir / "not-a-folder", changed), "and saving there says it failed");
        {
            std::string why;
            check(!mkdd::save_settings(dir / "not-a-folder", changed, &why) && !why.empty(), "and why, for the log");
            mkdd::Settings off = changed;
            off.save_allowed = false;
            why.clear();
            check(!mkdd::save_settings(dir, off, &why) && why.find("saving is off") != std::string::npos,
                  "a run that mustn't write the file over says so, not a write error");
            check(mkdd::save_settings(dir, changed, &why) && why.empty(), "saving successfully clears an earlier error");
        }
        // A file with mistakes: the game starts, the good lines kept, the bad ones at their defaults.
        const std::string broken = "[display]\nlook = crt\nvsync = maybe\nanisotropy = 3\n[nonsense]\nvolume = 3\n[sound]\nvolume = 40\n"
                                   "[player1]\na = key:Q, pad:Nope\nb = key:W\n[player2]\ncontroller = same\n[player3]\ncontroller = same\n";
        { std::ofstream(dir / "mkdd.ini", std::ios::binary) << broken; }
        std::vector<std::string> problems;
        const mkdd::Settings kept = mkdd::load_settings(dir, &problems);
        check(kept.look == host::Look::crt && kept.vsync == d.vsync && kept.anisotropy == d.anisotropy && kept.volume == 40 &&
                  kept.players[0].controls[mkdd::kCtlA] == d.players[0].controls[mkdd::kCtlA] &&
                  kept.players[0].controls[mkdd::kCtlB] == std::vector<Binding>{{Binding::kKey, 0, "W"}} &&
                  kept.players[1].controller == "same" && kept.players[2].controller.empty(),
              "a file with mistakes keeps every line that reads; the others (and a whole unknown section) are the defaults");
        check(!problems.empty() && problems[0].find("5 lines") != std::string::npos, "and the problems are told: five of them");
        check(std::filesystem::exists(dir / "mkdd.ini.bad") && [&] {
                  std::ifstream in(dir / "mkdd.ini.bad", std::ios::binary);
                  return std::string(std::istreambuf_iterator<char>(in), {}) == broken;
              }(),
              "the file as it was is kept as mkdd.ini.bad");
        std::string e;
        mkdd::Settings reread;
        check([&] {
                  std::ifstream in(dir / "mkdd.ini", std::ios::binary);
                  return mkdd::parse_settings(std::string(std::istreambuf_iterator<char>(in), {}), reread, e) && same(reread, kept);
              }(),
              "and mkdd.ini is written back clean");
        qilin::host::file_writes().wait();
        std::filesystem::remove_all(qilin::rt::storage_path(dir));
    }
    {
        // Lines ended by CR alone (old Mac endings) or a mix: each its own line, numbered as such.
        mkdd::Settings cr;
        std::string cr_error;
        check(mkdd::parse_settings("[display]\rvsync = false\r\n[sound]\rvolume = 40\r", cr, cr_error) && !cr.vsync && cr.volume == 40,
              "a settings file with CR line endings reads");
        check(error_of("[display]\rvsync = false\rvsync = maybe\r").find("line 3") != std::string::npos,
              "... and its errors name the line: " + error_of("[display]\rvsync = false\rvsync = maybe\r"));
        // A file saved as UTF-16 (Notepad's "Unicode", PowerShell 5's Out-File) reads as the same text in UTF-8.
        const std::string text = "[display]\nvsync = false\ngpu = \xC3\x89" "cran \xF0\x9F\x8E\xAE\n[sound]\nvolume = 40\n";
        const auto utf16 = [&](bool little) {
            std::string out = little ? std::string("\xFF\xFE") : std::string("\xFE\xFF");
            const auto unit = [&](uint32_t u) {
                out += char(little ? u & 0xFF : u >> 8), out += char(little ? u >> 8 : u & 0xFF);
            };
            for (size_t i = 0; i < text.size();) {  // (the UTF-8 above decoded: one, two and four bytes)
                const auto b = static_cast<unsigned char>(text[i]);
                uint32_t cp = b;
                size_t n = 1;
                if (b >= 0xF0) cp = b & 0x07u, n = 4;
                else if (b >= 0xE0) cp = b & 0x0Fu, n = 3;
                else if (b >= 0xC0) cp = b & 0x1Fu, n = 2;
                for (size_t k = 1; k < n; ++k) cp = cp << 6 | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
                i += n;
                if (cp >= 0x10000) unit(0xD800 + ((cp - 0x10000) >> 10)), unit(0xDC00 + ((cp - 0x10000) & 0x3FF));
                else unit(cp);
            }
            return out;
        };
        for (bool little : {true, false}) {
            mkdd::Settings s;
            std::string e;
            check(mkdd::parse_settings(utf16(little), s, e) && !s.vsync && s.volume == 40 && s.gpu == "\xC3\x89" "cran \xF0\x9F\x8E\xAE",
                  little ? "a settings file saved as UTF-16 (little-endian, with its mark) reads" : "and as UTF-16 big-endian");
        }
        std::string odd = utf16(true);
        odd += 'x';  // half a character at the end
        std::vector<std::string> errors;
        const mkdd::Settings kept = mkdd::parse_settings_keeping_going(odd, errors);
        check(!kept.vsync && kept.volume == 40 && errors.size() == 1, "a UTF-16 file cut in half a character keeps the lines before it");

        std::string malformed = utf16(true);
        const auto gpu_value = malformed.find(std::string("c\0r\0a\0n\0", 8));
        check(gpu_value != std::string::npos, "the UTF-16 fixture contains its expected GPU name");
        if (gpu_value != std::string::npos) {
            malformed.replace(gpu_value, 2, "\0\xD8", 2);
            const mkdd::Settings recovered = mkdd::parse_settings_keeping_going(malformed, errors);
            check(recovered.gpu.empty() && !recovered.vsync && recovered.volume == 40 && errors.size() == 1 &&
                      errors[0].starts_with("line 3:"),
                  "malformed UTF-16 within a device name rejects only the affected line");
            malformed.replace(gpu_value, 2, "\xFD\xFF", 2);
            const mkdd::Settings replacement = mkdd::parse_settings_keeping_going(malformed, errors);
            check(errors.empty() && replacement.gpu.find("\xEF\xBF\xBD") != std::string::npos,
                  "an explicit Unicode replacement character remains a valid part of the device name");
        }
    }
    {
        // Values written as the menu and the README show them: a percent sign, an x, ms.
        mkdd::Settings s;
        std::string e;
        check(mkdd::parse_settings("[display]\nrender_resolution = 4x\nmsaa = 8x\nanisotropy = 16x\nsharpness = 30%\nscanlines = 40 %\n"
                                   "hud_inset_x = 5%\n[sound]\nvolume = 80%\nlatency = 40 ms\n[controls]\nstick_deadzone = 12%\n"
                                   "rumble_strength = 70%\n",
                                   s, e) &&
                  s.scale == 4 && s.msaa == 8 && s.anisotropy == 16 && s.sharpness == 30 && s.scanlines == 40 && s.hud_inset_x == 5 &&
                  s.volume == 80 && s.sound_latency_ms == 40 && s.stick_deadzone == 12 && s.rumble_strength == 70,
              "settings: 4x, 8x, 16x, 80% and 40 ms read as the numbers");
        check(error_has("[sound]\nlatency = 40%\n", "latency is a whole number") && error_has("[sound]\nvolume = 80x\n", "volume is a whole number") &&
                  error_has("[display]\nrender_resolution = 9x\n", "render_resolution is auto") && error_has("[display]\nmsaa = x\n", "msaa is") &&
                  error_has("[sound]\nvolume = %\n", "volume is a whole number") &&
                  error_has("[display]\nwindow_x = left\n", "window_x is center or") && error_has("[display]\nwindow_width = 100\n", "window_width"),
              "settings: only a setting's own unit is taken, and a unit alone is still a mistake");
    }
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
