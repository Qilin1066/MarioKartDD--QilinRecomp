// When a player is told that a controller's battery is nearly empty: once, before it goes off in the middle of a race,
// and again only after it has been charged.
#pragma once

#include <cstdint>

namespace mkdd {

class PadBattery {
public:
    static constexpr int kLow = 10, kCharged = 25;  // percent
    // A port's controller as it is now (`id` 0: none; `percent` under 0: it doesn't say). True: tell the player now.
    bool look(uint32_t id, int percent, bool draining) {
        if (id != id_) id_ = id, told_ = false;
        if (id == 0 || percent < 0) return false;
        if (!draining || percent >= kCharged) told_ = false;
        if (told_ || !draining || percent > kLow) return false;
        return told_ = true;
    }

private:
    uint32_t id_ = 0;
    bool told_ = false;
};

}  // namespace mkdd
