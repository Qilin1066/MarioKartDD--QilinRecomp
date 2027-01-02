// Back and Start belong to the same controller and trigger once per press.
//
// Neither button of the chord reaches the game on its way to the menu: the
// first one pressed is kept from the game for kChordMs (game_buttons), and
// if the other follows in that time the menu opens and the game never saw
// either; otherwise it reaches the game late by that much (a tap shorter
// than that is still delivered, for kTapMs). Once the shortcut has fired,
// both stay hidden from the game until each is let go, so closing the menu
// with Start doesn't press Start in the game either. The event time measures
// the chord, and the poll time starts the lifetime of a buffered tap.
#pragma once

#include <array>
#include <cstdint>
#include <map>

namespace qilin {

class MenuShortcut {
public:
    static constexpr unsigned kBack = 1;
    static constexpr unsigned kStart = 2;
    static constexpr uint64_t kChordMs = 150;  // the second button's time to join the first
    static constexpr uint64_t kTapMs = 100;    // how long a held-back tap is shown to the game

    bool button(uint32_t id, bool start, bool down, bool menu_open, bool allowed,
                uint64_t event_ms = 0, uint64_t observed_ms = 0) {
        const unsigned bit = start ? kStart : kBack;
        if (!down) {
            const auto at = held_.find(id);
            // Focus loss can clear the chord before SDL delivers the release.
            // Only a release paired with a tracked press can rearm it.
            if (at != held_.end() && (at->second.held & bit)) {
                State& s = at->second;
                s.held &= ~(bit | kHandled);
                s.swallow &= ~bit;
                if (s.pending & bit) {
                    // Let go before the other button came: the game still gets its press.
                    s.pending &= ~bit;
                    // The game can only see the tap once the event queue has been read.
                    s.taps[start] = (observed_ms ? observed_ms : event_ms) + kTapMs;
                }
                if (s.held == 0 && !s.taps[0] && !s.taps[1]) held_.erase(at);
            }
            return false;
        }

        State& s = held_[id];
        if (s.held & bit) return false;
        s.held |= bit;
        if (s.held & kHandled) return false;
        if (!allowed) {
            s.held |= kHandled;
            return false;
        }
        const bool chord = s.held == (kBack | kStart) && s.pending && event_ms - s.since < kChordMs;
        if (!chord && !(menu_open && start)) {
            if (!menu_open && s.held == bit) {
                s.pending = bit;  // the first of the chord: held back for a moment
                s.since = event_ms;
            }
            return false;
        }
        s.held |= kHandled;
        s.swallow |= s.held & (kBack | kStart);
        s.pending = 0;
        s.taps = {};
        return true;
    }

    // What the game may see of this controller's Back and Start (`physical`,
    // kBack and kStart bits as held now) at `now_ms`.
    unsigned game_buttons(uint32_t id, unsigned physical, uint64_t now_ms) {
        const auto at = held_.find(id);
        if (at == held_.end()) return physical;
        State& s = at->second;
        unsigned shown = physical & ~s.swallow;
        if (s.pending && now_ms - s.since < kChordMs) shown &= ~s.pending;
        else s.pending = 0;
        for (unsigned button = 0; button < s.taps.size(); ++button) {
            if (now_ms < s.taps[button]) shown |= 1u << button;
            else s.taps[button] = 0;
        }
        if ((s.held & (kBack | kStart)) == 0 && !s.taps[0] && !s.taps[1] && s.pending == 0) held_.erase(at);
        return shown;
    }

    void remove(uint32_t id) { held_.erase(id); }
    void clear() { held_.clear(); }

private:
    static constexpr unsigned kHandled = 4;
    struct State {
        unsigned held = 0;     // kBack, kStart, kHandled
        unsigned swallow = 0;  // pressed for the shortcut: hidden from the game until let go
        unsigned pending = 0;  // the chord's first button, hidden until kChordMs after `since`
        uint64_t since = 0;
        std::array<uint64_t, 2> taps{};  // by button: when its buffered tap expires
    };
    std::map<uint32_t, State> held_;
};

}  // namespace qilin
