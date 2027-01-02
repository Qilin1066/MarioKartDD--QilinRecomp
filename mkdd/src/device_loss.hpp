// Going on after the graphics device is lost: the driver stopped or reset the GPU (its own fault, or its update, a card
// overheating, the computer woken from sleep). It ended the game, and with it the race and what wasn't saved.
//
// The thread that draws (main.cpp's loop) has host::throw_lost on: the Vulkan call that finds out throws
// host::DeviceLost, which ends the loop's pass. Then, in this order:
//
//   1. the menu gives back what it draws with       Menu::device_lost
//   2. the renderer is destroyed                    ~Renderer: nothing in it may wait for a fence for ever, or throw
//   3. the recorder is told to send all again       gx::send_textures_again
//   4. the display makes a new device               host::Display::renew_device
//   5. a new renderer on it, as at the start        Renderer(gpu, scale, ...), after_device_loss(): the frames it draws may
//                                                   name and release textures the old one had; those are drawn blank
//   6. the menu draws again                         Menu::device_renewed
//
// The game's threads only see a renderer that takes no frame for a second or two. Its textures come from its own memory
// again; a copy of the screen that it made once, to keep, is blank until it makes it anew. Until a frame has come whose
// textures are all there (gx::textures_whole_from) the frames are drawn but not shown.
#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <vector>

namespace mkdd {

// How often is too often: the fourth loss within two minutes ends the program with the reason, as the first did before. From
// the second on the new device is a plain one (host::Gpu::set_plain), and the third may be the first that was lost with all
// of that care, so it has one more go (from Ridge Racer 7 QilinRecomp).
class DeviceLosses {
public:
    using Time = std::chrono::steady_clock::time_point;
    // Another one: how long to leave the driver alone before asking it for a device; nothing: give up.
    std::optional<std::chrono::milliseconds> another(Time now) {
        std::erase_if(at_, [now](Time t) { return now - t > std::chrono::minutes(2); });
        at_.push_back(now);
        if (at_.size() >= 4) return std::nullopt;
        return std::chrono::milliseconds(500) * int(at_.size());
    }
    std::size_t lately() const { return at_.size(); }

private:
    std::vector<Time> at_;
};

}  // namespace mkdd
