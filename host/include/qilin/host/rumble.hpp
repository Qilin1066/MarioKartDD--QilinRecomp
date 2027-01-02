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
    void preview(uint64_t now, uint16_t strength, Send send) {
        preview_until_ = 0;
        if (send(strength, strength)) {
            if (strength) preview_until_ = now + 500;
            low_ = high_ = strength;
            uncertain_ = false;
        } else {
            uncertain_ = true;
        }
        // A preview is a separate hardware command. Future gameplay output
        // and explicit stops must observe it even when their own state agrees.
        renew_at_ = retry_start_at_ = retry_stop_at_ = 0;
    }

    template <class Send>
    void update(uint64_t now, uint16_t low, uint16_t high, Send send, bool keep_preview = false) {
        if (keep_preview && now < preview_until_) return;
        preview_until_ = 0;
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
    uint64_t preview_until_ = 0;
};

}  // namespace qilin::host
