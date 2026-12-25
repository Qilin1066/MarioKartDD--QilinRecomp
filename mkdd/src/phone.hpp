// What a phone is given by its kind (issue #8, a Redmi 14C: Mali-G52 MC2, two fast cores of eight,
// a 90 Hz screen): whether its GPU counts as a low-end one, and the refresh to ask Android's display
// for. Pure, so weak_device_test can check it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mkdd {

namespace phone_detail {
constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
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
    for (; at < text.size() && (text[at] < '0' || text[at] > '9'); ++at)
        if (text[at] != ' ' && text[at] != '(' && text[at] != ')' && lower(text[at]) != 't' && lower(text[at]) != 'm') return 0;
    unsigned n = 0;
    for (; at < text.size() && text[at] >= '0' && text[at] <= '9' && n < 100000; ++at) n = n * 10 + unsigned(text[at] - '0');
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
        for (const std::string_view small : {"mali-g31", "mali-g51", "mali-g52", "mali-g57", "mali-t"})
            if (find(name, small) != std::string_view::npos) return true;
        const unsigned cores = number_after(name, " mc");  // ("Mali-G68 MC2"; Vulkan's name often hasn't it)
        return cores != 0 && cores <= 2;
    }
    if (const unsigned adreno = number_after(name, "adreno")) return adreno < 615 || (adreno >= 700 && adreno < 710);
    return find(name, "powervr") != std::string_view::npos;
}

// The refresh to ask the display for, in Hz (0: no wish, the system's own). At the game's own frame
// rate, its field rate (59.94, or 50 for a PAL console showing PAL): a 90 Hz screen shows 60 frames a
// second unevenly, one picture for one refresh and the next for two (11 and 22 ms), which feels
// slower than an even 60, and on a 60 Hz mode (or 120) each frame gets the same time. With pictures
// between frames at a rate of the player's own (`custom_hz`), that; at the display's (0), no wish.
constexpr float display_rate_to_ask(bool between_frames, double custom_hz, double field_hz) {
    if (!between_frames) return float(field_hz);
    return custom_hz > 0 ? float(custom_hz) : 0.0f;
}

}  // namespace mkdd
