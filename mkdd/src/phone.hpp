// What a phone or tablet is asked for and what it says of itself: its heat, its battery mode, and
// the clocks the game's threads need (Android; the heat on an iPad too). Elsewhere nothing. And what one is
// given by its kind (issue #8, a Redmi 14C: Mali-G52 MC2, two fast cores of eight, a 90 Hz screen):
// whether its GPU counts as a low-end one (pure: weak_device_test checks it). The refresh asked of
// the display is PhoneRules.java's.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mkdd::phone {

// Android's thermal status, 0 none to 6 shutdown (0 where there is none to ask); an iPad's in the same scale.
int thermal_status();
// Hot from "severe" on (the clocks are being taken down), until it is "light" again: not to and fro at the edge.
constexpr bool hot_after(bool hot, int status) { return hot ? status >= 2 : status >= 3; }
// Pictures between the game's frames are left out: none of a hot phone's work that isn't the game's,
// unless they are few (at most 30 a second more than its frames), and none in a battery mode.
constexpr bool fewer_pictures(bool hot, bool saving, double present_hz, double field_hz) {
    return saving || (hot && (present_hz <= 0 || present_hz > field_hz + 32));
}

#if defined(QILIN_ANDROID) || defined(QILIN_IOS)
// Main thread, once a second: looks at the heat. True when it became hot or cool again.
bool look();
bool hot();
bool saving();
void set_saving(bool on);  // the phone's battery mode (any thread)
#else
inline bool look() { return false; }
inline bool hot() { return false; }
inline bool saving() { return false; }
#endif

#if defined(QILIN_ANDROID)
// The phone's own motor, for touch play without a controller (main thread, each pass; `strength` 0-100).
void rumble(bool on, unsigned strength);
// Called by a thread that paces frames, at least once a frame: tells the system how much of each
// sixtieth of a second it worked (its processor time), so the cores' clocks follow the game rather
// than an average that comes too late. MKDD_PHONE_HINTS=0: not.
void frame_work();
#else
inline void rumble(bool, unsigned) {}
inline void frame_work() {}
#endif

}  // namespace mkdd::phone

namespace mkdd {

namespace phone_detail {
constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
constexpr bool digit(char c) { return c >= '0' && c <= '9'; }
constexpr size_t find(std::string_view text, std::string_view what) {
    for (size_t i = 0; i + what.size() <= text.size(); ++i) {
        size_t k = 0;
        while (k < what.size() && lower(text[i + k]) == lower(what[k])) ++k;
        if (k == what.size()) return i;
    }
    return std::string_view::npos;
}
// The number that follows `what` (spaces and "(TM)" skipped), 0 if none.
constexpr unsigned number_after(std::string_view text, std::string_view what) {
    size_t at = find(text, what);
    if (at == std::string_view::npos) return 0;
    at += what.size();
    for (; at < text.size() && !digit(text[at]); ++at)
        if (text[at] != ' ' && text[at] != '(' && text[at] != ')' && lower(text[at]) != 't' && lower(text[at]) != 'm') return 0;
    unsigned n = 0;
    for (; at < text.size() && digit(text[at]) && n < 100000; ++at) n = n * 10 + unsigned(text[at] - '0');
    return n;
}
}  // namespace phone_detail

// A GPU that can't be expected to draw the wide picture's doubled columns at 60 frames a second:
// by the name Vulkan gives it, or a phone with 4 GB of memory or less (`ram_bytes`, 0: unknown),
// whose GPU shares that memory and its bandwidth. Bifrost Malis with few cores (G31, G51, G52, G57,
// or any whose name says one or two cores), Adreno 5xx, the 6xx below 615 and 7xx below 710,
// and PowerVR's. Not a desktop GPU's name, nor the faster phones'.
constexpr bool low_end_gpu(std::string_view name, uint64_t ram_bytes) {
    using namespace phone_detail;
    if (ram_bytes != 0 && ram_bytes <= uint64_t{4608} << 20) return true;  // (a "4 GB" phone has ~3.7 GB for Android)
    if (find(name, "mali") != std::string_view::npos) {
        if (find(name, "mali-t") != std::string_view::npos || find(name, "mali t") != std::string_view::npos) return true;
        unsigned model = number_after(name, "mali-g");
        if (!model) model = number_after(name, "mali g");
        if (model == 31 || model == 51 || model == 52 || model == 57) return true;
        unsigned cores = number_after(name, " mc");  // ("Mali-G68 MC2"; Vulkan's name often hasn't it)
        if (!cores) cores = number_after(name, " mp");
        return cores != 0 && cores <= 2;
    }
    if (const unsigned adreno = number_after(name, "adreno")) return adreno < 615 || (adreno >= 700 && adreno < 710);
    return find(name, "powervr") != std::string_view::npos;
}

}  // namespace mkdd
