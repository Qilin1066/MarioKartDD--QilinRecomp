#pragma once

#include <algorithm>
#include <cstdint>

namespace qilin::host {

// A motor's strength while the game asks for it: everybody's percent, and of that the player's own.
inline uint16_t rumble_level(bool on, unsigned all, unsigned own) {
    return on ? static_cast<uint16_t>(65535u * std::min(all, 100u) / 100u * std::min(own, 100u) / 100u) : uint16_t{0};
}

// Track the last command the device accepted. A failed command can leave
// the hardware state uncertain, so a later request must still reach it.
class RumbleOutput {
public:
    template <class Send>
    void update(uint64_t now, uint16_t low, uint16_t high, Send send) {
        const bool active = low || high;
        if (!uncertain_ && low == low_ && high == high_ && (!active || now < renew_at_)) return;
        uint64_t& retry_at = active ? retry_start_at_ : retry_stop_at_;
        if (now < retry_at) return;
        if (send(low, high)) {
            uncertain_ = false;
            low_ = low;
            high_ = high;
            renew_at_ = now + 100;
            retry_start_at_ = retry_stop_at_ = 0;
        } else {
            uncertain_ = true;
            retry_at = now + (active ? 100 : 20);
        }
    }

private:
    bool uncertain_ = false;
    uint16_t low_ = 0, high_ = 0;
    uint64_t renew_at_ = 0, retry_start_at_ = 0, retry_stop_at_ = 0;
};

}  // namespace qilin::host
