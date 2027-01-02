#pragma once

// What the sound output does about a queue that keeps running dry (audio.cpp). No SDL here:
// audio_transition_test checks it. (From Rhythm Heaven Fever QilinRecomp.)
#include <algorithm>
#include <array>
#include <cstdint>

namespace qilin::host {

// More sound queued ahead while the set latency proves too short. A queue that
// keeps running dry, because the system wakes the threads later than it did (a power plan's change, a
// laptop put on its charger), crackled for as long as that lasted; the player had to find the
// latency setting. Three dry moments within ten seconds add 10 ms, at most 40; a minute without one
// takes 10 ms off again, and longer each time that proves too soon. The queue follows by its
// resampling, or at the dry moment by the silence that is put there anyway.
class AudioCushion {
public:
    static constexpr int kStepMs = 10, kMostMs = 40;
    static constexpr uint64_t kWindowMs = 10'000, kCalmMs = 60'000, kLongestCalmMs = 16 * kCalmMs;
    // The game's sound this late is a stall (a load, a window being moved): no cushion covers it.
    static constexpr double kStallMs = 150;

    // The queue ran dry at `now`, the game's sound having come `waited_ms` after the block before.
    // True: the cushion grew.
    bool dry(uint64_t now, double waited_ms) {
        if (waited_ms > kStallMs) return false;
        calm_since_ = now;
        const uint64_t third = at_[1];  // (the dry moment two before this one; +1 as kept)
        at_ = {now + 1, at_[0]};
        if (ms_ >= kMostMs || third == 0 || now + 1 - third > kWindowMs) return false;
        ms_ += kStepMs;
        at_ = {};
        if (shrunk_) calm_ = std::min(2 * calm_, kLongestCalmMs), shrunk_ = false;
        return true;
    }
    int ms(uint64_t now) {
        if (ms_ > 0 && now - calm_since_ >= calm_) ms_ -= kStepMs, calm_since_ = now, shrunk_ = true;
        return ms_;
    }

    void resume(uint64_t now) {
        at_ = {};
        calm_since_ = now;
    }

private:
    int ms_ = 0;
    bool shrunk_ = false;
    uint64_t calm_ = kCalmMs, calm_since_ = 0;
    std::array<uint64_t, 2> at_{};  // the last two dry moments, plus 1 (0: none)
};

}  // namespace qilin::host
