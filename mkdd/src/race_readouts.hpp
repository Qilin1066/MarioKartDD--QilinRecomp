// What the program shows of a race over the game's picture: how fast each view's kart goes and what its player presses.
// The game's thread writes it (enhance.cpp at a frame's end, pad.cpp as the game reads the controllers), the menu's
// draws it (Menu::draw_race_readouts).
#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

#include "input.hpp"

namespace mkdd::readouts {

inline std::atomic<unsigned> g_views{0};                      // the race's cameras; 0: none
inline std::array<std::atomic<float>, 4> g_kmh{};             // by view; below 0: not known
inline std::array<std::atomic<uint64_t>, 4> g_pressed{};      // by port: packed
inline std::atomic<bool> g_driving{false};                    // a race being driven (not its pause, its start or its end)

inline uint64_t packed(const GcPad& p) {
    const auto byte = [](int v) { return uint64_t(uint8_t(v)); };
    return uint64_t(p.buttons) | byte(p.stick_x) << 16 | byte(p.stick_y) << 24 | uint64_t(p.l) << 32 | uint64_t(p.r) << 40 | uint64_t(p.connected) << 48;
}
inline GcPad unpacked(uint64_t v) {
    return {(v >> 48 & 1) != 0, uint16_t(v), int8_t(v >> 16), int8_t(v >> 24), 0, 0, uint8_t(v >> 32), uint8_t(v >> 40)};
}

struct Area {
    float x = 0, y = 0, w = 0, h = 0;
};
// The picture in a window (all of it shown, the black at the sides or above and below).
inline Area picture(float w, float h, float shape) {
    const float wide = h * shape;
    return wide <= w ? Area{(w - wide) / 2, 0, wide, h} : Area{0, (h - w / shape) / 2, w, w / shape};
}
// A view of so many in the picture, as the game divides it: two one above the other, three and four in quarters.
inline Area view(Area p, unsigned count, unsigned i) {
    if (count == 2) return {p.x, p.y + p.h / 2 * float(i), p.w, p.h / 2};
    if (count > 2) return {p.x + p.w / 2 * float(i % 2), p.y + p.h / 2 * float(i / 2), p.w / 2, p.h / 2};
    return p;
}
// The speed as it is written, the same number as the race's own meter: its miles are 0.7 of its kilometres (8014A508).
inline int shown_speed(float kmh, bool miles) { return int(std::lround(std::fabs(kmh) * (miles ? 0.7f : 1.0f))); }

}  // namespace mkdd::readouts
