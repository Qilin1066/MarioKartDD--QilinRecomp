// The player's own keys and buttons for the program (settings.hpp's Hotkey): each press taken once, however long it is
// held, and not at all while the menu's closing press is still down. What a press does: Menu::hotkey.
#pragma once

#include <cstdint>

#include "settings.hpp"

namespace mkdd {

class HotkeyPresses {
public:
    // Which are held now; the newly pressed ones, a bit each. `blocked`: a press now is used up, and does nothing.
    uint32_t look(const bool (&held)[kHotkeyCount], bool blocked) {
        uint32_t now = 0;
        for (unsigned h = 0; h < kHotkeyCount; ++h) now |= uint32_t(held[h]) << h;
        const uint32_t fresh = now & ~was_;
        was_ = now;
        return blocked ? 0 : fresh;
    }

private:
    uint32_t was_ = 0;
};

}  // namespace mkdd
