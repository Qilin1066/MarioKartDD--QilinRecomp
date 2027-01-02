// The HUD on a picture wider than the game drew it for (hud.cpp): the frame is
// stretched across the screen with everything flat in it, and what isn't
// meant to fill the width is squeezed back to its own proportions about a
// point that depends on where it is. Only gx.hpp is needed, so the recorder's
// tests link it without the game's patches (enhance.cpp gives it the widening).
#pragma once

#include <atomic>
#include <cstdint>

#include "gx.hpp"

namespace mkdd::hud {

// Where flat parts go: kept at the nearer side of their view (a part in the
// middle third keeps its place), all in the middle 4:3, or left stretched.
// The settings' Hud, in its order.
enum class Place : uint8_t { edges, middle, stretched };
void set_place(Place p);

// How many times wider than drawn the frame now ending will be shown (1:
// nothing to do). Asked once per frame, on the thread that records.
void set_widening_source(float (*source)());

// Whether a flat draw follows something in the 3D scene (a mark over a kart,
// a flare): such a part is squeezed about its own centre wherever it is. The
// recorder's matrix tags answer this once they exist; without a source,
// nothing does.
void set_follows_world(bool (*source)(const gx::Frame&, const gx::Draw&));

// Whether the frame now ending is play (a race, the award scene, the staff
// roll: enhance.cpp's in_race), where the HUD's insets apply. Asked once per
// frame, on the thread that records; without a source, frames shown wider are.
void set_play_source(bool (*source)());

// The HUD moved in from the screen's edges (the settings' custom placement):
// parts at a side of their view moved toward its middle by `across` of the
// view's width, and those also in its top or bottom third by `down` of its
// height (fractions, 0 to 0.25; 0, 0: where the game puts them). In play
// only, at any shape (4:3 too).
void set_insets(float across, float down);
// The parts at the sides smaller, 0.5 to 1 of the game's own size, each about its own edge; those in the middle (the
// countdown, the messages, the pause menu) keep theirs. In play only, as the insets.
void set_size(float size);
// The parts at the sides not drawn while a race is being driven (set_driven: pad.cpp, from the game's own state):
// paused, after the finish and everywhere else they are there.
void set_hidden(bool hidden);
inline std::atomic<bool> g_driven{false};
inline void set_driven(bool driven) { g_driven.store(driven, std::memory_order_relaxed); }
// The rule for that, in EFB pixels: the move (dx, dy) of a part spanning
// [x0, x1] and [y0, y1] in a view spanning [left, right] and [top, bottom];
// false if it stays (it fills the view's width, is in the middle third across,
// or reaches the middle from a side, as anchor_of keeps it about the middle).
bool inset_of(float left, float right, float top, float bottom, float x0, float x1, float y0, float y1, float across, float down,
              float& dx, float& dy);

// A finished frame, before it goes to the renderer: its flat draws placed.
void place(gx::Frame& frame);

// The rule itself, in EFB pixels: where a part spanning [x0, x1] in a view
// spanning [left, right] is squeezed about; false if it's left as it is (it
// fills the view's width, or the HUD is stretched).
bool anchor_of(Place p, float left, float right, float x0, float x1, bool follows_world, float& anchor);

}  // namespace mkdd::hud
