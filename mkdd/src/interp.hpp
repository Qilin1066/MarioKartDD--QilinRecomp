// Pictures between two of the game's frames (frame rates above its own).
//
// The game steps its logic and draws once per retrace (59.94 Hz or 50 Hz),
// with no time step to scale (docs/enhancements.md, A), so more pictures a
// second can only come from here: the renderer keeps two consecutive recorded
// frames and draws the newer one's draw list again with its position matrices
// moved part of the way back towards the older one's. The guest takes no part
// and can't see it.
//
// Which matrix of the older frame belongs to a matrix of the newer one is told
// by the tags the two native loaders give (mtxtag.cpp; gx.hpp's Load): the
// n-th load by one tag into one slot in each frame is the same thing, as long
// as both frames have as many. Each loaded matrix is split into the camera's
// view (given with the tag) and the model's own; the two are blended apart,
// rotations as rotations (a wheel turns half a revolution a tick), and put
// together again. What has no partner keeps its place in the world under the
// blended camera; a camera that cuts, a model that jumps, flat (orthographic)
// drawing and anything untagged are drawn as the newer frame has them.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "gx.hpp"
#include "qilin/rt/system.hpp"
#include "settings.hpp"

namespace mkdd::mtxtag {
// The two matrix loaders, natively (mtxtag.cpp): for rt::provide, once the plan
// marks 80067A64-80067AE8 and 800C20D8-800C2128 replaced. Asking for them is
// what says they are in (installed()).
std::span<const qilin::rt::Provided> replacements();
// And the wrappers of Race2D::drawPlayerMark (8014573C), drawAlarm (80146CF0) and drawBomb
// (80147B1C), which the plan must wrap: for rt::provide too.
std::span<const qilin::rt::Provided> wrappers();
bool installed();
// For hud::set_follows_world: a flat draw that follows something in the 3D
// scene, as far as the tags tell (the lens flare; see mtxtag.cpp for what they can't).
bool follows_world(const gx::Frame& frame, const gx::Draw& draw);
// Takes down which models are the karts' wheels (gx::kContextWheel), for the frame drawn next:
// once a frame, on the game's thread, as its drawing ends (enhance::frame_drawn).
void note_wheels(bool race);
bool is_wheel(uint32_t ex_model);  // the ExModel's address
}  // namespace mkdd::mtxtag

namespace mkdd::interp {

// ---- pacing (main.cpp; enhance.hpp's frame-rate pair forwards here)

// Pictures between frames can be offered: the tagged matrix loaders are in the
// build (mtxtag::replacements() was given to the runtime).
bool supported();
// The frame-rate setting, with the display's refresh in Hz (0: not known).
// original: every frame is shown as it comes, nothing is held back
// and nothing blended. display and unlimited: the newest frame is held for
// one logic tick while pictures blended from the one before towards it are
// shown, one a refresh (display), as fast as they draw (unlimited) or at `display_hz`,
// the player's own number then (custom).
void set_frame_rate(FrameRate rate, double display_hz);
// Display or unlimited interpolation is supported and enabled at the current
// VI rate. Display mode also needs a refresh rate faster than the game.
bool between_frames(double field_hz);
// unlimited: present without waiting for the retrace.
bool unlimited();
// custom: at a number of the player's own, by a clock where that is below the display's refresh.
bool custom();
// The pictures a tick where the rate asked for is a whole multiple of the game's (0: it isn't, or
// there is none). A picture's phase, from the frame before (0) to the newest itself (1), is
// BetweenClock's (between_clock.hpp).
unsigned steps(double field_hz);

// Whether state `state` of `f` draws the 3D scene (FSR 3's, renderer.cpp): a perspective
// projection, the one first drawn under its camera's view where the frame has views (not a
// separate perspective pass's, such as the countdown's).
bool scene_state(const gx::Frame& f, size_t state);

// ---- blending (renderer.cpp)

// A model's matrix in two frames (three rows of four), taken apart so that what turns
// between them keeps its size: a rotation, a scale and a translation, each blended alone.
struct Motion {
    enum class Kind : uint8_t {
        entries,        // no rotation describes one of them (flat, or mirrored in one frame only): entry by entry
        axes,           // a scale along the model's own axes (s: three), then the rotation
        stretch_first,  // sheared: a stretch (s: a symmetric 3x3), then the rotation
        stretch_last,   // sheared: the rotation, then a stretch (a wheel spinning in a scaled kart)
    } kind;
    float q[2][4], s[2][9];
    float m[2][12];
    // The turn from q[0] to q[1] the short way (motion_of): its angle, or 0 where it is so small that
    // the two are weighed straight; one over its sine; and q[1]'s sign.
    float angle, per_sine, sign;
};
void motion_of(const float a[12], const float b[12], Motion& out);
void motion_at(const Motion& motion, float t, float out[12]);

// A kart's wheel whose angle the game set back to 0 between the two frames. The angle grows by up
// to 25 degrees a tick and past 3.14 radians, half a revolution, it starts again at 0
// (KartCtrl::SetTireDispRound, 802B1608): the wheels' tyres and treads look the same turned by
// half. `b`, turned on by that half, is then the wheel a little further on from `a`, and the turn
// between is the one the player sees, not 155 to 180 degrees back. False: no such jump (`out` unset).
bool wheel_turned_on(const float a[12], const float b[12], float out[12]);

// Two rows (S and T) of a texture matrix that turns the texture about a point (a helicopter's
// rotor, a car's wheels: 36 and 12 degrees a tick), as that turn: entry by entry the texture
// shrinks towards the point between frames (by 5% at 36 degrees) and its centre wanders.
struct TextureTurn {
    float angle;   // radians, the short way round
    float at[2];   // the point that stays, in texture coordinates
};
bool texture_turn(const float a[2][4], const float b[2][4], TextureTurn& out);
void texture_turned(const float a[2][4], const TextureTurn& turn, float t, float out[2][4]);

// The maths, for the tests: motion_of and motion_at in one.
void blend_matrix(const float a[12], const float b[12], float t, float out[12]);
// A cut between two frames' views that their projections show (interp.cpp: the field of view or
// the depth range jumping in a tick), for the tests.
bool projection_jump(const gx::View& a, const gx::View& b);

class Blender {
public:
    // Pair `cur`'s matrix loads and views with `prev`'s (once a frame, as it
    // arrives). False: nothing of this frame can be blended (the picture
    // between is the newer frame's).
    bool pair(const gx::Frame& prev, const gx::Frame& cur);
    // `cur`'s states for a picture at `phase` (0 to 1) into `out` (room for
    // cur.states.size()): position and normal matrices, lights and
    // projections moved towards the frame before; at 1, cur's own, bit for bit.
    // `held`, if given, is the caller's note of what `out` holds (0: nothing known; it stays with the
    // buffer, which only this writes): a second picture of the same pair then writes only what moves.
    void states(const gx::Frame& cur, float phase, gx::State* out, uint64_t* held = nullptr);
    // The same into parts of states, for a caller that has each part once: what moves alone is written (the
    // rest is the caller's, as `cur` has it). `out` + matrices[i] is where state i's matrices are (gx::State's
    // posmtx and nrmmtx), `out` + lights[i] its lights and projection; states that repeat the part of the one
    // before (`repeats`) are left out. `out` is only written: it can be the GPU's memory.
    void parts(const gx::Frame& cur, float phase, uint8_t* out, const std::vector<uint32_t>& matrices, const std::vector<uint32_t>& lights);
    // Whether state i has the matrices (kMatrices), or the lights, projection, materials and XF registers (kLights), of
    // state i - 1 in every picture of this pair.
    static constexpr uint8_t kMatrices = 1, kLights = 2;
    uint8_t repeats(size_t i) const { return repeats_[i]; }
    // What the last pair() found (the tests, the stats line).
    struct Counts {
        uint32_t loads = 0, paired = 0, alone = 0, jumped = 0, views = 0, cuts = 0;
        uint32_t textures = 0, texture_snaps = 0;  // texture matrices blended, and left as the newer frame has them (a wrap, a jump)
        bool still = false;  // pair() was false because nothing moved since the frame before
    };
    const Counts& counts() const { return counts_; }

private:
    void pair_textures(const gx::Frame& prev, const gx::Frame& cur);
    void plan(const gx::Frame& cur);
    void plan_repeats(const gx::Frame& cur);
    template <class Out>
    void move(const gx::Frame& cur, float t, const Out& out);
    struct Key {
        uint64_t key;  // tag and id
        uint32_t slot, view, index;
    };
    struct Pose {  // a camera: rotation (a quaternion) and eye position
        float q[4], t[3];
    };
    struct Prepared {
        uint8_t how;  // 0 as loaded, 1 paired, 2 alone (the newer matrix under the blended view)
        bool rests;     // (1, 2) where it is before the camera at both ends: exactly the game's own matrix
        Motion motion;  // (alone: only m[1])
        float mv0[12];  // paired: the older frame's matrix as it was loaded (phase 0 is exactly it)
        uint32_t prev;  // paired: the older frame's load
        bool turned_on;  // paired: a wheel whose angle started again (wheel_turned_on); motion's newer matrix is that one
    };
    // One of a state's texture matrices (XF rows 30-59, GX_TEXMTX0-9), blended from that of the older
    // frame's matching material state under its first paired position load. Counts and image
    // bindings must agree: an animated texture moves without borrowing another material's transform.
    struct TexBlend {
        uint32_t row;
        float from[3][4], to[3][4];  // (to: with a wheel's reflection turned on as its matrix is)
        bool turned;                 // turned about a point (texture_turn), by `turn`
        TextureTurn turn;
    };
    std::vector<TexBlend> tex_;
    struct TexMove {  // two states' texture matrices compared, by the blocks of the frames they lie in (texture_moves)
        uint64_t pair = 0;  // pairs_, when it was found: the blocks are another frame's after that
        std::array<const uint8_t*, 3> was{}, now{};
        uint32_t first = 0, last = 0, snaps = 0;  // which of tex_; how many jumped
        bool wheel = false, still = false;
    };
    std::array<TexMove, 256> tex_moves_;
    const TexMove& texture_moves(const gx::Frame& prev, uint32_t j, const gx::Frame& cur, uint32_t i, bool wheel);
    struct TexRange {
        uint32_t first = 0, last = 0;
    };
    std::vector<TexRange> tex_at_;      // each state's in tex_ (states with the same matrices have the same ones)
    std::vector<uint32_t> tex_states_;  // the states that have some
    // What of the newer frame's states moves in a picture between, found once for the pair (plan).
    // A position matrix as a state holds it, and the load it came from.
    struct Stand {
        uint32_t load, next;  // next: another of the same load, held otherwise (kNone: none)
        float mv[12];
    };
    struct SlotWork {  // a slot of a state: its position matrix and the normal matrix with it
        uint32_t state, stand, slot;
        float normal[3][4];
    };
    struct MarkWork {  // a HUD mark's matrix that follows the scene
        uint32_t state, slot;
        float from[12], to[12];
    };
    struct LightSet {  // eight lights under one view: position and direction
        uint32_t view;
        float at[8][2][4];
    };
    struct StateWork {
        uint32_t state, view;
        uint32_t lights;  // the LightSet
        bool projection;  // the view's own, which moves
    };
    std::vector<Stand> stands_;
    std::vector<uint32_t> first_stand_;
    std::vector<SlotWork> slot_works_;
    std::vector<MarkWork> mark_works_;
    std::vector<LightSet> light_sets_;
    std::vector<StateWork> state_works_;
    std::vector<uint8_t> repeats_;      // (repeats)
    std::vector<float> lit_;            // scratch: the light sets, moved
    std::vector<uint8_t> prev_scene_, cur_scene_;  // each state: whether its projection is the scene's
    size_t planned_ = 0;                // the states planned for (0: none)
    uint64_t pairs_ = 0;                // pairs made: what `held` notes
    struct TextureState { uint32_t load, state; };
    std::vector<TextureState> prev_tex_states_, cur_tex_states_;
    std::vector<uint8_t> matched_loads_;
    struct ViewPair {
        bool blend;
        Pose from, to;      // the camera: rotation and eye position
        float inverse[12];  // of the newer view
        float projection[2][6];
        bool has_projection, zooms;  // zooms: the projection differs between the two
        float inverse0[12];          // of the older view
        float far_z;
    };
    // A load's matrix with the view taken off (its own), and that as rotation, scale and translation.
    struct World {
        float m[12];
        float q[4], s[3], t[3];
        bool rigid, known, parted;
    };
    std::vector<World> prev_worlds_, cur_worlds_;
    uint64_t kept_serial_ = 0;  // the frame cur_keys_, cur_worlds_ and cur_scene_ are of (0: none): the next pair's older one
    std::vector<Key> prev_keys_, cur_keys_;
    std::vector<Prepared> prepared_;  // one for each of cur's loads
    std::vector<ViewPair> views_;
    std::vector<float> last_step_;    // each view's eye movement in the pair before (below 0: not known)
    uint64_t stepped_serial_ = ~uint64_t{0};  // the newer frame of the pair last_step_ is from (gx::Frame::serial)
    std::vector<float> blended_;      // scratch: twelve floats a load, then a view
    Counts counts_;
};

// The maths, for the tests: motion_of and motion_at in one.
void blend_matrix(const float a[12], const float b[12], float t, float out[12]);

}  // namespace mkdd::interp


