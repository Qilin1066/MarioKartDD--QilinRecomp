// Which of the game's own pictures are left out while the GPU is behind, so that the game keeps its speed.
//
// The game computes sixty frames a second and the renderer draws each. A GPU that can't draw sixty held the game
// back: everything ran slow, the sound with it. Once the load says so (gpu_load.hpp's leaving_out), the game may run a
// few frames ahead of the renderer (kFramesAhead), and a frame that has a newer one waiting behind it isn't drawn
// (Renderer::leave_out): what the player sees has fewer steps, at the game's own speed. No more than kMostInRow one
// after the other: a GPU slower than that slows the game again rather than showing a slide show.
#pragma once

namespace mkdd {

class PictureSkip {
public:
    static constexpr unsigned kMostInRow = 3;       // (fifteen pictures a second at the least)
    static constexpr unsigned kFramesAhead = 5;     // frames queued, the copies that end them counted too (usually 2)
    // A frame's turn, with `waiting` newer pictures behind it: whether to leave it out.
    bool leave_out(bool allowed, unsigned waiting) const { return allowed && waiting > 0 && row_ < kMostInRow; }
    void left_out() { ++row_; }
    void drawn() { row_ = 0; }

private:
    unsigned row_ = 0;
};

}  // namespace mkdd
