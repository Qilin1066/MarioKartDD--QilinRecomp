// The touch controls' geometry and fingers, for screens SDL reports the fingers of (an iPad, a handheld or
// tablet PC): the same controls and sizes as the Android app's (TouchLayout.java), which draws its own.
// Without SDL or ImGui; touch_test.cpp runs it.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "input.hpp"

namespace mkdd {

inline constexpr unsigned kTouchSizeLeast = 60, kTouchSizeMost = 160;  // percent (Settings::touch_size)

class TouchLayout {
public:
    enum Control : unsigned { kSteer, kDrift, kItem, kSwap, kBack, kStart, kConfirm, kMenu, kControls };
    struct Place {
        float x = 0, y = 0, radius = 0;
        bool contains(float px, float py) const { return radius > 0 && (px - x) * (px - x) + (py - y) * (py - y) <= radius * radius; }
    };
    // Kept in the settings under these; shown through the menu's language.
    static constexpr const char* kNames[kControls] = {"Steer", "Drift", "Item", "Swap", "B", "Start", "Confirm", "Menu"};
    static constexpr uint16_t kCodes[kControls] = {0, kGcR, kGcX, kGcZ, kGcB, kGcStart, kGcA, 0};

    // The usable part of the screen (`left`, `top`, `width`, `height`), the display's own scale, the player's
    // size (percent) and places ("Drift=0.9,0.8;": centres as parts of the usable screen).
    void arrange(float left, float top, float width, float height, float density, unsigned size, std::string_view places) {
        left_ = left, top_ = top, width_ = width, height_ = height;
        const float s = std::min(density * 1.1f, std::min(width / 800.0f, height / 420.0f)) * float(size) / 100.0f;
        scale_ = std::isfinite(s) && s > 0 ? s : 0.0f;
        const float k = scale_, spacing = 100 * k, small = 30 * k, drift = 40 * k, margin = 20 * k;
        const float edge = top + height, main_x = left + width - margin - drift, main_y = edge - margin - small - spacing * 0.5f;
        const float side_x = main_x - spacing * std::sqrt(3.0f) * 0.5f;
        controls_[kSteer] = {left + 96 * k, edge - 104 * k, 74 * k};
        controls_[kDrift] = {main_x, main_y, drift};
        controls_[kItem] = {side_x, main_y - spacing * 0.5f, small};
        controls_[kSwap] = {side_x, main_y + spacing * 0.5f, small};
        controls_[kBack] = {main_x, main_y - spacing, small};
        controls_[kStart] = {left + width / 2, edge - 48 * k, 29 * k};
        controls_[kConfirm] = {left + width / 2 + 90 * k, edge - 48 * k, 36 * k};
        controls_[kMenu] = {left + width - margin - small, top + margin + small, small};
        for (unsigned c = 0; c < kControls; ++c)
            if (float x = 0, y = 0; scale_ > 0 && place_of(places, kNames[c], x, y)) put(controls_[c], left + x * width, top + y * height);
        clear();
    }
    float scale() const { return scale_; }
    const Place& at(unsigned control) const { return controls_[control]; }
    // The control under a point, whichever are shown now (kControls: none).
    unsigned find(float x, float y) const {
        for (unsigned c = kControls; c-- > 0;)
            if (controls_[c].contains(x, y)) return c;
        return kControls;
    }

    // On track the accelerator is held by the game's side (touch.hpp): no A to press.
    bool shown(unsigned control) const { return control != kConfirm || !driving_; }
    // Whether anything drawn changed.
    bool driving(bool on) {
        if (driving_ == on) return false;
        driving_ = on;
        for (unsigned i = count_; on && i-- > 0;)
            if (fingers_[i].control == kConfirm) fingers_[i] = fingers_[--count_];
        sample();
        return true;
    }

    // A finger's event; whether it is the controls'. (Ids as SDL gives them; a finger's place is kept.)
    bool down(uint64_t finger, float x, float y) {
        const unsigned c = find(x, y);
        if (c == kControls || !shown(c) || (c == kSteer && held(kSteer))) return false;
        Finger* f = finger_of(finger);
        if (!f) {
            if (count_ == fingers_.size()) return false;
            f = &fingers_[count_++];
        }
        *f = {finger, c, x, y};
        sample();
        return true;
    }
    bool move(uint64_t finger, float x, float y) {
        Finger* f = finger_of(finger);
        if (!f) return false;
        f->x = x, f->y = y;
        sample();
        return true;
    }
    // The control it was on (kControls: none of them).
    unsigned up(uint64_t finger) {
        Finger* f = finger_of(finger);
        if (!f) return kControls;
        const unsigned c = f->control;
        *f = fingers_[--count_];
        sample();
        return c;
    }
    void clear() {
        count_ = 0;
        sample();
    }
    bool held(unsigned control) const {
        for (unsigned i = 0; i < count_; ++i)
            if (fingers_[i].control == control) return true;
        return false;
    }
    bool pressed(unsigned control) const { return control == kSteer ? held(kSteer) : (down_ >> control & 1) != 0; }
    uint16_t buttons() const { return buttons_; }
    int stick_x() const { return x_; }  // -100..100
    int stick_y() const { return y_; }

    static bool place_of(std::string_view places, std::string_view name, float& x, float& y) {
        while (!places.empty()) {
            const size_t end = std::min(places.find(';'), places.size());
            const std::string_view item = places.substr(0, end);
            places.remove_prefix(std::min(end + 1, places.size()));
            const size_t equals = item.find('='), comma = item.find(',');
            if (equals == item.npos || comma == item.npos || comma < equals || item.substr(0, equals) != name) continue;
            return part(item.substr(equals + 1, comma - equals - 1), x) && part(item.substr(comma + 1), y);
        }
        return false;
    }
    // `places` with one control at a point of the screen.
    std::string places_with(std::string_view places, unsigned control, float x, float y) const {
        std::string out;
        const std::string_view name = kNames[control];
        while (!places.empty()) {
            const size_t end = std::min(places.find(';'), places.size());
            const std::string_view item = places.substr(0, end);
            if (!item.empty() && item.substr(0, item.find('=')) != name) out.append(item).append(";");
            places.remove_prefix(std::min(end + 1, places.size()));
        }
        if (width_ <= 0 || height_ <= 0) return out;
        const auto whole = [](float v) { return unsigned(std::lround(std::clamp(v, 0.0f, 1.0f) * 10000.0f)); };
        const unsigned a = whole((x - left_) / width_), b = whole((y - top_) / height_);
        char text[48];
        std::snprintf(text, sizeof text, "%s=%u.%04u,%u.%04u;", kNames[control], a / 10000, a % 10000, b / 10000, b % 10000);
        return out + text;
    }
    // Whether the text is places of these controls and nothing else (the settings file's).
    static bool good_places(std::string_view places) {
        while (!places.empty()) {
            const size_t end = std::min(places.find(';'), places.size());
            const std::string_view item = places.substr(0, end);
            places.remove_prefix(std::min(end + 1, places.size()));
            if (item.empty()) continue;
            bool known = false;
            float x = 0, y = 0;
            for (const char* name : kNames) known = known || place_of(item, name, x, y);
            if (!known) return false;
        }
        return true;
    }

private:
    struct Finger {
        uint64_t id = 0;
        unsigned control = kControls;
        float x = 0, y = 0;
    };
    // "0.1234": digits and a point, whatever the system's locale; from 0 to 1.
    static bool part(std::string_view text, float& out) {
        unsigned whole = 0, below = 0, unit = 1;
        size_t i = 0;
        for (; i < text.size() && text[i] >= '0' && text[i] <= '9' && i < 2; ++i) whole = whole * 10 + unsigned(text[i] - '0');
        if (i == 0) return false;
        if (i < text.size()) {
            if (text[i++] != '.' || i == text.size() || text.size() - i > 6) return false;
            for (; i < text.size(); ++i, unit *= 10) {
                if (text[i] < '0' || text[i] > '9') return false;
                below = below * 10 + unsigned(text[i] - '0');
            }
        }
        out = float(whole) + float(below) / float(unit);
        return out <= 1.0f;
    }
    void put(Place& p, float x, float y) const {
        const auto inside = [&](float at, float from, float length) {
            return length < 2 * p.radius ? from + length / 2 : std::clamp(at, from + p.radius, from + length - p.radius);
        };
        p.x = inside(x, left_, width_), p.y = inside(y, top_, height_);
    }
    Finger* finger_of(uint64_t id) {
        for (unsigned i = 0; i < count_; ++i)
            if (fingers_[i].id == id) return &fingers_[i];
        return nullptr;
    }
    void sample() {
        buttons_ = 0, down_ = 0, x_ = y_ = 0;
        for (unsigned i = 0; i < count_; ++i) {
            const Finger& f = fingers_[i];
            const Place& p = controls_[f.control];
            if (f.control == kSteer) {
                const float x = (f.x - p.x) / p.radius, y = (p.y - f.y) / p.radius, far = std::max(1.0f, std::sqrt(x * x + y * y));
                x_ = int(std::lround(x / far * 100.0f)), y_ = int(std::lround(y / far * 100.0f));
            } else if (p.contains(f.x, f.y)) {
                buttons_ |= kCodes[f.control], down_ |= 1u << f.control;
            }
        }
    }

    std::array<Place, kControls> controls_{};
    std::array<Finger, 16> fingers_{};
    unsigned count_ = 0;
    float left_ = 0, top_ = 0, width_ = 0, height_ = 0, scale_ = 0;
    bool driving_ = false;
    uint16_t buttons_ = 0;
    unsigned down_ = 0;
    int x_ = 0, y_ = 0;
};

}  // namespace mkdd
