// The HUD's place on a widened picture (docs/enhancements.md, "The flat
// squeeze"). The game's cameras are widened and its 608x448 frame is shown
// stretched; the 3D comes out right, and whatever is drawn flat (orthographic
// projection: the HUD, J2D) is too wide by the same factor. A flat draw is
// squeezed across by 1/widening about an anchor, by scaling the first row of
// its state's projection (x' = x / w + anchor (1 - 1/w) in clip space; w is 1
// in an orthographic projection), in a copy of the state that only it uses.
//
// What's left alone: draws that fill their view's width (fades, wipes, the
// screen effects' quads, letterbox bars, backgrounds: nine tenths or more),
// and draws a later texture copy of the frame reads back (an effect's work
// area, not the HUD).
//
// A view is the draw's viewport cut by its scissor box, so a player's HUD in
// a half or a quarter of the screen keeps to it. But J2D also scissors every
// pane to its own box (J2DPane::draw sets the scissor to the pane's clip
// rectangle, its bounds cut by its parents'), so a small scissor is a clip,
// not a view: such a draw is measured against the view it lies in (a port:
// a scissor covering most of its viewport both ways, from any draw of the
// frame), only its part inside the clip counts, and the clip is squeezed
// with it. Without that, the item roulette's icon filled its own box, was
// left stretched, and showed outside its squeezed window.
//
// Draws on one line (most of their height shared, no more than 3% of the
// view's width apart) are one part and move together. Overlapping draws with
// different anchors stay separate, so a centre effect cannot pull the map
// away from its edge. Except for a trail: a thin line from the view's middle
// out to a part at a side, inside that part's height, carries the part with it
// (the end-of-race menu's stars, each at the outer end of its trail from the
// menu: on their own they went to the screen's edges, far from the text).
// And except for twins: two parts of one size, level, at the two sides of a
// wide part midway between them, go with it, whatever else is drawn there. The
// menu's trails shrink and grow for seven frames each time the cursor moves,
// while the stars travel between two lines: the trail reaches no star then,
// and at every move of the cursor the stars went out to the edges and back.
//
// The HUD moved in from the screen's edges (the settings' custom placement,
// as Simpsons Road Rage QilinRecomp has it): in play (a race, at 4:3 or
// wider), a part at a side of its view (not reaching its middle) is moved
// toward the middle by a share of the view's width, and one also in the top
// or bottom third by a share of its height, through the same copy of the
// projection (a translation added to rows 0 and 1). Smaller (set_size), such a part shrinks about the
// edge it is at, and about the top, the bottom or its own middle; hidden (set_hidden), it isn't drawn
// while a race is driven.
#include "hud.hpp"
#include "kept_geometry.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <numeric>

namespace mkdd::hud {
namespace {

std::atomic<Place> g_place{Place::edges};
using WideningSource = float (*)();
using FollowsSource = bool (*)(const gx::Frame&, const gx::Draw&);
std::atomic<WideningSource> g_widening{nullptr};
std::atomic<FollowsSource> g_follows{nullptr};
std::atomic<bool (*)()> g_play{nullptr};
std::atomic<float> g_inset_across{0.0f}, g_inset_down{0.0f};  // fractions of the view (set_insets)
std::atomic<float> g_size{1.0f};
std::atomic<bool> g_hidden{false};

constexpr float kFills = 0.9f;     // of the view's width: not a part of the HUD
constexpr float kLineGap = 0.03f;  // of the view's width: pieces of one line
constexpr float kReaches = 0.05f;  // of the view's width: a part this near the middle reaches it
constexpr float kTwinsApart = 0.5f;    // of the view's width, at least: two twins' centres
constexpr float kTwinsAlike = 0.005f;  // of the view's width: how far their sizes and levels may differ
constexpr float kTwinsEven = 0.01f;    // of the view's width: how far from midway the part between them may be
constexpr float kTwinsHold = 0.25f;    // of the view's width, at least: that part's own
constexpr float kPort = 0.45f;     // of the viewport, both ways: a scissor this large bounds a view (a quarter is 0.498)

struct Box {
    float x0, y0, x1, y1;  // EFB pixels
};

// The draw's viewport, and that cut by its scissor box.
Box viewport_of(const gx::Draw& d) {
    const float x = d.viewport[0], y = d.viewport[1], w = d.viewport[2], h = d.viewport[3];
    return {x, y, x + w, y + h};
}
Box cut(const Box& v, const gx::Draw& d) {
    return {std::max(v.x0, float(d.scissor[0])), std::max(v.y0, float(d.scissor[1])), std::min(v.x1, float(d.scissor[0] + d.scissor[2])),
            std::min(v.y1, float(d.scissor[1] + d.scissor[3]))};
}
// Whether the draw's scissor bounds a view (the screen, a half, a quarter) rather than clipping a pane.
bool is_port(const gx::Draw& d) {
    return float(d.scissor[2]) >= kPort * d.viewport[2] && float(d.scissor[3]) >= kPort * d.viewport[3];
}

struct Flat {
    uint32_t draw;
    float left, right, top, bottom;  // the clipped view, EFB pixels
    float x0, x1, y0, y1;  // the draw's extent (inside its clip, if its scissor is one), EFB pixels
    float original_center;
    float sign;            // the vertex shader's flip of x (the viewport's width negative)
    float flip;            // and of y (as the extent's y is found)
    bool follows;
    bool clip;             // its scissor clips a pane: squeezed with it
    int lane;              // left, centre or right anchor; overlays cannot join another lane
    bool twin;             // one of two alike beside a part midway between them: goes with that part alone
    bool twins_trail;      // a trail (below) that ends at a twin: carries nothing else
    bool banner;           // a word across the view (below): about the view's middle, and goes with nothing
};

// A word written across the view: START and the like, a picture far wider than tall, about the middle. It grows past
// the view's edges (START's is 672 to 840 of 608 wide, its own margins outside), where it was taken for a screen effect
// and left stretched; as it fades its two copies fly apart to the sides, and each jumped to its side's edge. Under
// kBeyond a picture as wide as the view is a backdrop, which must fill it; GOAL! and the award's title, 560 wide and
// with a margin at both sides, are words.
constexpr float kBeyond = 1.04f;
constexpr float kEdge = 0.001f;  // of the view's width: a picture that ends at the view's edge is made to fill it
bool across_view(const Flat& f) {
    const float width = f.right - f.left, height = f.bottom - f.top, w = f.x1 - f.x0, h = f.y1 - f.y0;
    if (f.clip || f.follows || h < 0.1f * height || h > 0.6f * height || w < 0.6f * width) return false;
    if (w >= kBeyond * width) return true;
    if (std::abs(0.5f * (f.x0 + f.x1) - 0.5f * (f.left + f.right)) > 0.15f * width) return false;
    if (std::min(f.x1, f.right) - std::max(f.x0, f.left) < kFills * width) return true;
    return std::abs(f.x0 - f.left) > kEdge * width && std::abs(f.x1 - f.right) > kEdge * width;
}

// Whether `t` is the trail of `h`, a part at a side of the same view: a line under half h's height,
// inside it, with one end at the view's middle and the other at h (within a line's gap of it). The
// end-of-race menu draws each star's trail as three such lines (608 wide: 120..304 to a star at
// 77..123, each line 4 pixels high beside the star's 45). The countdown, which also overlaps the map, crosses the
// middle, so it is no trail and leaves the map at its edge. Its speed lines do run from the middle to the map for six
// frames of each number, and took it with them, there and back: what a trail carries is no taller than kTrailed.
constexpr float kTrailed = 0.2f;  // of the view's height (a star's 45 of 448; the map's 290)
bool trails_to(const Flat& t, const Flat& h) {
    if (h.lane == 0) return false;  // (the two are in one view: the caller has seen to it)
    if (h.y1 - h.y0 > kTrailed * (h.bottom - h.top)) return false;
    if (!(2 * (t.y1 - t.y0) < h.y1 - h.y0) || t.y0 < h.y0 || t.y1 > h.y1) return false;
    const float width = t.right - t.left, middle = 0.5f * (t.left + t.right), reach = kReaches * width, gap = kLineGap * width;
    const float inner = h.lane < 0 ? t.x1 : t.x0, outer = h.lane < 0 ? t.x0 : t.x1;
    return std::abs(inner - middle) <= reach && h.x0 - gap <= outer && outer <= h.x1 + gap;
}

bool same_view(const Flat& a, const Flat& b) { return a.left == b.left && a.right == b.right && a.top == b.top && a.bottom == b.bottom; }

// Whether `a` and `b`, in one view, are alike, level, and far apart (Twins, above). The end-of-race
// and pause menus' stars: 36 to 47 pixels across (they pulse), their centres 407 or 408 of 608 apart.
bool twins(const Flat& a, const Flat& b) {
    const float width = a.right - a.left, alike = kTwinsAlike * width;
    return std::abs((a.x0 + a.x1) - (b.x0 + b.x1)) >= 2 * kTwinsApart * width && std::abs((a.x1 - a.x0) - (b.x1 - b.x0)) <= alike &&
           std::abs(a.y0 - b.y0) <= alike && std::abs(a.y1 - b.y1) <= alike;
}
// Whether `m` is the wide part midway between the twins `a` and `b`, some of it at their level (the
// menu's lines are 40 pixels apart and 32 high: a star on its way from one to the next meets both).
// Midway between the twins, not in the view: the menu slides in from a side with its stars.
bool between(const Flat& m, const Flat& a, const Flat& b) {
    const float width = m.right - m.left, one = 0.5f * (a.x0 + a.x1), other = 0.5f * (b.x0 + b.x1);
    return m.x1 - m.x0 >= kTwinsHold * width && m.x0 > std::min(one, other) && m.x1 < std::max(one, other) &&
           std::abs(0.5f * (m.x0 + m.x1) - 0.5f * (one + other)) <= kTwinsEven * width && std::min(m.y1, a.y1) > std::max(m.y0, a.y0);
}

// A wipe of squares (TWipeCheck: the screen's every second square, which darken before a race appears): many parts of
// one size that reach from side to side and from top to bottom are one screen effect, not parts at its sides and in its
// middle. Taken apart, they left gaps between the sides' squares and the middle's, and overlapped. Taken out here; so
// are three or more stripes as high as the view (TWipeLineA's, which sweep across it).
constexpr size_t kTiles = 20;  // at least
void leave_tiles(std::vector<Flat>& flats) {
    const auto stripe = [](const Flat& o) { return !o.clip && !o.follows && o.y0 <= o.top + 0.5f && o.y1 >= o.bottom - 0.5f; };
    for (size_t i = 0; i < flats.size(); ++i) {
        if (!stripe(flats[i])) continue;
        const Flat one = flats[i];
        const auto of_these = [&](const Flat& o) { return same_view(o, one) && stripe(o); };
        if (std::count_if(flats.begin(), flats.end(), of_these) >= 3) std::erase_if(flats, of_these), i = size_t(-1);
    }
    if (flats.size() < kTiles) return;
    thread_local std::vector<uint8_t> seen;
    seen.assign(flats.size(), 0);
    bool any = false;
    for (size_t i = 0; i + kTiles <= flats.size(); ++i) {
        if (seen[i]) continue;
        const Flat& one = flats[i];
        const float w = one.x1 - one.x0, h = one.y1 - one.y0;
        const auto alike = [&](const Flat& o) {
            return same_view(o, one) && !o.clip && !o.follows && std::abs(o.x1 - o.x0 - w) < 0.01f * w + 0.01f && std::abs(o.y1 - o.y0 - h) < 0.01f * h + 0.01f;
        };
        size_t n = 0;
        float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
        for (size_t j = i; j < flats.size(); ++j)
            if (!seen[j] && alike(flats[j])) ++n, x0 = std::min(x0, flats[j].x0), x1 = std::max(x1, flats[j].x1), y0 = std::min(y0, flats[j].y0), y1 = std::max(y1, flats[j].y1);
        const bool tiles = n >= kTiles && std::min(x1, one.right) - std::max(x0, one.left) >= kFills * (one.right - one.left) &&
                           std::min(y1, one.bottom) - std::max(y0, one.top) >= kFills * (one.bottom - one.top);
        any = any || tiles;
        for (size_t j = flats.size(); j-- > i;)
            if (!seen[j] && alike(flats[j])) seen[j] = tiles ? 2 : 1;
    }
    if (!any) return;
    size_t kept = 0;
    for (size_t i = 0; i < flats.size(); ++i)
        if (seen[i] != 2) flats[kept++] = flats[i];
    flats.resize(kept);
}

// The extent of a draw's vertices as the vertex shader places them.
template <class VertexAt>
void extent(const gx::Frame& f, const gx::Draw& d, const gx::State& s, VertexAt v, float lo[2], float hi[2]) {
    uint32_t placed = ~0u;  // the matrix row `by` is for: the projection and that matrix in one
    float by[2][4] = {};
    const auto one = [&](const auto& p) {
        const uint32_t row = p.matrices[0] & 63u;
        if (row != placed) {
            placed = row;
            for (unsigned a = 0; a < 2; ++a) {
                const float* r = s.projection[a];
                for (unsigned c = 0; c < 4; ++c) by[a][c] = c == 3 ? r[3] : 0.0f;
                for (unsigned k = 0; k < 3; ++k)
                    for (unsigned c = 0; c < 4; ++c) by[a][c] += r[k] * s.posmtx[std::min(row + k, 63u)][c];
            }
        }
        for (unsigned a = 0; a < 2; ++a) {
            const float c = by[a][0] * p.pos[0] + by[a][1] * p.pos[1] + by[a][2] * p.pos[2] + by[a][3];
            lo[a] = std::min(lo[a], c), hi[a] = std::max(hi[a], c);
        }
    };
    if (d.direct)
        for (uint32_t i = 0; i < d.index_count; ++i) one(v(d.first_index + i));
    else
        for (uint32_t i = 0; i < d.index_count; ++i) one(v(gx::frame_index(f, d.first_index + i)));
}

}  // namespace

void set_place(Place p) { g_place.store(p, std::memory_order_relaxed); }
void set_widening_source(float (*source)()) { g_widening.store(source, std::memory_order_relaxed); }
void set_follows_world(bool (*source)(const gx::Frame&, const gx::Draw&)) { g_follows.store(source, std::memory_order_relaxed); }
void set_play_source(bool (*source)()) { g_play.store(source, std::memory_order_relaxed); }
void set_insets(float across, float down) {
    g_inset_across.store(std::clamp(across, 0.0f, 0.25f), std::memory_order_relaxed);
    g_inset_down.store(std::clamp(down, 0.0f, 0.25f), std::memory_order_relaxed);
}

void set_size(float size) { g_size.store(std::clamp(size, 0.5f, 1.0f), std::memory_order_relaxed); }
void set_hidden(bool hidden) { g_hidden.store(hidden, std::memory_order_relaxed); }

bool inset_of(float left, float right, float top, float bottom, float x0, float x1, float y0, float y1, float across, float down,
              float& dx, float& dy) {
    dx = dy = 0;
    const float width = right - left, height = bottom - top;
    if (!(width > 0) || !(height > 0) || !(across > 0 || down > 0)) return false;
    if (std::min(x1, right) - std::max(x0, left) >= kFills * width) return false;
    const float centre = 0.5f * (x0 + x1), middle = 0.5f * (left + right), reach = kReaches * width;
    // At a side, and not reaching the middle (anchor_of keeps such a part about the middle).
    if (centre < left + width / 3 && x1 < middle - reach) dx = across * width;
    else if (centre > right - width / 3 && x0 > middle + reach) dx = -across * width;
    else return false;
    const float level = 0.5f * (y0 + y1);
    if (level < top + height / 3) dy = down * height;
    else if (level > bottom - height / 3) dy = -down * height;
    return dx != 0 || dy != 0;
}

bool anchor_of(Place p, float left, float right, float x0, float x1, bool follows_world, float& anchor) {
    const float width = right - left;
    if (p == Place::stretched || !(width > 0)) return false;
    if (std::min(x1, right) - std::max(x0, left) >= kFills * width) return false;
    const float centre = 0.5f * (x0 + x1), middle = 0.5f * (left + right), reach = kReaches * width;
    if (follows_world) anchor = centre;
    else if (p == Place::middle) anchor = middle;
    // Mostly at a side but reaching the view's middle (the countdown's speed lines trail its number
    // from the left to the middle): about the middle, so the inner end stays where it was drawn and
    // what it leads to (the number: perspective, never squeezed) keeps it. Pulled to the edge, the
    // lines were left as stray bands across the view.
    else if (centre < left + width / 3) anchor = x1 >= middle - reach ? middle : left;
    else if (centre > right - width / 3) anchor = x0 <= middle + reach ? middle : right;
    else anchor = centre;
    return true;
}

void place(gx::Frame& f) {
    const auto source = g_widening.load(std::memory_order_relaxed);
    const auto follows = g_follows.load(std::memory_order_relaxed);
    const float w = source ? source() : 1.0f;  // one snapshot of each callback for the whole frame
    f.widening = w;  // presentation must use this frame's shape, even with no HUD or a stretched HUD
    const Place p = g_place.load(std::memory_order_relaxed);
    // Squeezed back to their proportions on a wider picture; moved in by the insets in play.
    const bool squeezing = w > 1.001f && p != Place::stretched;
    const float across = g_inset_across.load(std::memory_order_relaxed), down = g_inset_down.load(std::memory_order_relaxed);
    const auto play = g_play.load(std::memory_order_relaxed);
    const bool insets = (across > 0 || down > 0) && (play ? play() : w > 1.001f);
    const bool playing = play ? play() : w > 1.001f;
    const float size = playing ? g_size.load(std::memory_order_relaxed) : 1.0f;
    const bool sizing = size < 0.999f;
    const bool hiding = playing && g_hidden.load(std::memory_order_relaxed) && g_driven.load(std::memory_order_relaxed);
    if (!squeezing && !insets && !sizing && !hiding) return;
    const Place lanes = squeezing ? p : Place::edges;  // (the parts' sides, for joining them into lines)

    // Record view bounds and the much sparser colour copies in a single packet pass.
    struct ColourCopy { size_t packet; Box box; };
    thread_local std::vector<Box> ports;
    thread_local std::vector<ColourCopy> copies;
    ports.clear();
    copies.clear();
    for (size_t pi = 0; pi < f.packets.size(); ++pi) {
        const gx::Packet& pk = f.packets[pi];
        if (pk.kind == gx::Packet::kCopy) {
            const gx::Copy& c = f.copies[pk.index];
            if (!c.to_xfb && !c.from_depth) {
                // Unclamped filter taps can read one EFB row on either side.
                const float y0 = float(c.src[1]) - (!c.clamp_top && c.filter[0] != 0 ? 1.0f : 0.0f);
                const float y1 = float(c.src[1] + c.src[3]) + (!c.clamp_bottom && c.filter[2] != 0 ? 1.0f : 0.0f);
                copies.push_back({pi, {float(c.src[0]), y0, float(c.src[0] + c.src[2]), y1}});
            }
        }
        if (pk.kind != gx::Packet::kDraw) continue;
        const gx::Draw& d = f.draws[pk.index];
        if (!is_port(d)) continue;
        const Box b = cut(viewport_of(d), d);
        if (!(b.x1 > b.x0) || !(b.y1 > b.y0)) continue;
        if (std::none_of(ports.begin(), ports.end(), [&](const Box& q) { return q.x0 == b.x0 && q.y0 == b.y0 && q.x1 == b.x1 && q.y1 == b.y1; }))
            ports.push_back(b);
    }

    thread_local std::vector<Flat> flats;
    flats.clear();
    thread_local gx::State s;  // only the fields used for HUD extents are read
    uint32_t s_at = ~0u;
    bool flat_state = false;
    auto next_copy = copies.cbegin();
    for (uint32_t pi = 0; pi < f.packets.size(); ++pi) {
        if (f.packets[pi].kind != gx::Packet::kDraw) continue;
        const gx::Draw& d = f.draws[f.packets[pi].index];
        if (d.index_count == 0) continue;
        if (d.state != s_at) {
            s_at = d.state;
            f.states.read(s_at, offsetof(gx::State, projection) + 15 * sizeof(float), sizeof(float), &s.projection[3][3]);
            flat_state = s.projection[3][3] == 1.0f;
            if (flat_state) {
                f.states.read(s_at, offsetof(gx::State, posmtx), sizeof s.posmtx, s.posmtx);
                f.states.read(s_at, offsetof(gx::State, projection), 2 * sizeof s.projection[0], s.projection);
                f.states.read(s_at, offsetof(gx::State, pixel_center), 2 * sizeof(float), s.pixel_center);
            }
        }
        if (!flat_state) continue;  // perspective: the cameras' business
        float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
        if (d.pipeline.small_vertices == gx::kLayoutTiny) extent(f, d, s, [&f](uint32_t i) -> const gx::TinyVertex& { return gx::tiny_vertex(f, i); }, lo, hi);
        else if (d.pipeline.small_vertices) extent(f, d, s, [&f](uint32_t i) -> const gx::SmallVertex& { return gx::small_vertex(f, i); }, lo, hi);
        else extent(f, d, s, [&f](uint32_t i) -> const gx::Vertex& { return f.vertices[i]; }, lo, hi);
        if (!std::isfinite(lo[0]) || !std::isfinite(hi[0])) continue;
        Flat fl{};
        fl.draw = f.packets[pi].index;
        fl.sign = s.pixel_center[0] < 0 ? -1.0f : 1.0f;
        const float vx = d.viewport[0], vw = d.viewport[2];
        const float a = vx + (fl.sign * lo[0] + 1) * 0.5f * vw, b = vx + (fl.sign * hi[0] + 1) * 0.5f * vw;
        fl.x0 = std::min(a, b), fl.x1 = std::max(a, b);
        fl.original_center = std::midpoint(a, b);
        const float flip = s.pixel_center[1] < 0 ? 1.0f : -1.0f;  // (the shader's, then Vulkan's y down)
        fl.flip = flip;
        const float ya = d.viewport[1] + (1 - flip * lo[1]) * 0.5f * d.viewport[3], yb = d.viewport[1] + (1 - flip * hi[1]) * 0.5f * d.viewport[3];
        fl.y0 = std::min(ya, yb), fl.y1 = std::max(ya, yb);
        Box view = cut(viewport_of(d), d);
        if (!(view.x1 > view.x0) || !(view.y1 > view.y0)) continue;
        fl.clip = !is_port(d);
        if (fl.clip) {
            // A pane's clip: what shows of the draw is inside it, and its view is the smallest port
            // holding the clip's centre (else its viewport).
            fl.x0 = std::max(fl.x0, view.x0), fl.x1 = std::min(fl.x1, view.x1);
            fl.y0 = std::max(fl.y0, view.y0), fl.y1 = std::min(fl.y1, view.y1);
            if (!(fl.x1 > fl.x0) || !(fl.y1 > fl.y0)) continue;  // nothing of it shows
            const float cx = 0.5f * (view.x0 + view.x1), cy = 0.5f * (view.y0 + view.y1);
            Box in = viewport_of(d);
            float area = 1e30f;
            for (const Box& q : ports)
                if (q.x0 <= cx && cx <= q.x1 && q.y0 <= cy && cy <= q.y1 && (q.x1 - q.x0) * (q.y1 - q.y0) < area)
                    in = q, area = (q.x1 - q.x0) * (q.y1 - q.y0);
            view = in;
        }
        fl.left = view.x0, fl.right = view.x1, fl.top = view.y0, fl.bottom = view.y1;
        if (fl.x1 <= fl.left || fl.x0 >= fl.right || fl.y1 <= fl.top || fl.y0 >= fl.bottom) continue;
        fl.banner = d.textures[0] >= 0 && across_view(fl);
        if (!fl.banner && std::min(fl.x1, fl.right) - std::max(fl.x0, fl.left) >= kFills * (fl.right - fl.left)) continue;
        // Read back by a texture copy later in the frame: something's work area.
        const Box visible{std::max(fl.x0, view.x0), std::max(fl.y0, view.y0),
                          std::min(fl.x1, view.x1), std::min(fl.y1, view.y1)};
        while (next_copy != copies.cend() && next_copy->packet <= pi) ++next_copy;
        if (std::any_of(next_copy, copies.cend(), [&](const ColourCopy& copy) {
                const Box& copy_bounds = copy.box;
                return copy_bounds.x0 < visible.x1 && copy_bounds.x1 > visible.x0 &&
                       copy_bounds.y0 < visible.y1 && copy_bounds.y1 > visible.y0;
            })) continue;
        fl.follows = follows && follows(f, d);
        float anchor;
        fl.banner = fl.banner && !fl.follows;
        if (fl.banner) anchor = 0.5f * (fl.left + fl.right);
        else if (!anchor_of(lanes, fl.left, fl.right, fl.x0, fl.x1, fl.follows, anchor)) continue;
        fl.lane = anchor == fl.left ? -1 : anchor == fl.right ? 1 : 0;
        flats.push_back(fl);
    }
    leave_tiles(flats);
    if (flats.empty()) return;

    // An expanding centre overlay must not absorb the right-hand map.
    // Adjacent text can still cross an anchor boundary as one line.
    thread_local std::vector<uint32_t> part;
    part.resize(flats.size());
    std::iota(part.begin(), part.end(), 0u);
    const auto root = [&](uint32_t i) {
        while (part[i] != i) i = part[i] = part[part[i]];
        return i;
    };
    // Twins first: with the part between them they are one, and with nothing they happen to cover
    // (the right star of a pause menu lies on the map, which stays at its edge).
    for (uint32_t i = 0; i < flats.size(); ++i)
        for (uint32_t j = i + 1; j < flats.size(); ++j) {
            Flat& a = flats[i];
            Flat& b = flats[j];
            if (a.follows || b.follows || !same_view(a, b) || !twins(a, b)) continue;
            for (uint32_t m = 0; m < flats.size(); ++m) {
                if (m == i || m == j || flats[m].follows || !same_view(flats[m], a) || !between(flats[m], a, b)) continue;
                a.twin = b.twin = true;
                part[root(i)] = root(m), part[root(j)] = root(m);
            }
        }
    // Their trails are theirs: one at its full length ends on that map too, and would carry it to the menu.
    for (uint32_t i = 0; i < flats.size(); ++i)
        for (uint32_t t = 0; t < flats.size() && flats[i].twin; ++t) {
            if (flats[t].twin || flats[t].follows || !same_view(flats[t], flats[i]) || !trails_to(flats[t], flats[i])) continue;
            flats[t].twins_trail = true;
            part[root(t)] = root(i);
        }
    // (The countdown's speed lines are as many rows, one below the other, over more than a part's height: they took the
    // players' portraits at the left with them as they took the map.)
    const auto carries = [](const Flat& t, const Flat& h) {
        return !t.twins_trail && trails_to(t, h) && std::none_of(flats.begin(), flats.end(), [&](const Flat& u) {
            return same_view(u, t) && std::abs(u.x0 - t.x0) < 1 && std::abs(u.x1 - t.x1) < 1 && std::abs((u.y1 - u.y0) - (t.y1 - t.y0)) < 1 && (u.y1 <= h.y0 || u.y0 >= h.y1);
        });
    };
    for (uint32_t i = 0; i < flats.size(); ++i)
        for (uint32_t j = i + 1; j < flats.size(); ++j) {
            const Flat& a = flats[i];
            const Flat& b = flats[j];
            if (!same_view(a, b) || a.follows || b.follows || a.twin || b.twin || a.banner || b.banner) continue;
            const float gap = std::max(a.x0, b.x0) - std::min(a.x1, b.x1);
            const float ha = a.y1 - a.y0, hb = b.y1 - b.y0;
            if (a.lane != b.lane && (gap < 0 || std::max(ha, hb) > 2 * std::min(ha, hb)) && !carries(a, b) && !carries(b, a)) continue;
            const float shared = std::min(a.y1, b.y1) - std::max(a.y0, b.y0);
            if (shared < 0.5f * std::min(a.y1 - a.y0, b.y1 - b.y0) || !(shared > 0)) continue;
            if (gap > kLineGap * (a.right - a.left)) continue;
            part[root(i)] = root(j);
        }
    thread_local std::vector<float> x0, x1, y0, y1;
    x0.assign(flats.size(), 1e30f), x1.assign(flats.size(), -1e30f);
    y0.assign(flats.size(), 1e30f), y1.assign(flats.size(), -1e30f);
    for (uint32_t i = 0; i < flats.size(); ++i) {
        const uint32_t r = root(i);
        x0[r] = std::min(x0[r], flats[i].x0), x1[r] = std::max(x1[r], flats[i].x1);
        y0[r] = std::min(y0[r], flats[i].y0), y1[r] = std::max(y1[r], flats[i].y1);
    }

    struct Made {
        uint32_t from, to;
        float anchor, dx, dy, about_x, about_y;
    };
    thread_local std::vector<Made> made;  // states already copied for an anchor, this frame
    made.clear();
    const float k = squeezing ? 1.0f / w : 1.0f;
    for (uint32_t i = 0; i < flats.size(); ++i) {
        const Flat& fl = flats[i];
        const uint32_t r = root(i);
        float at = 0.5f * (fl.left + fl.right);
        // Each individual draw already passed the full-width-effect check.
        // A group of small sprites spanning the view is still HUD, not a fade.
        if (squeezing) {
            if (fl.follows) at = fl.original_center;  // a clipped mark still points at the same place in the scene
            else if (!fl.banner) anchor_of(p, fl.left, fl.right, x0[r], x1[r], false, at);
        }
        float dx = 0, dy = 0;  // the insets' move, EFB pixels (a mark over the scene stays on what it marks)
        const bool moved = insets && !fl.follows && inset_of(fl.left, fl.right, fl.top, fl.bottom, x0[r], x1[r], y0[r], y1[r], across, down, dx, dy);
        gx::Draw& d = f.draws[fl.draw];
        // A part at a side of its view: smaller about that side, or not drawn at all.
        float side = 0;
        const bool at_side = (sizing || hiding) && !fl.follows && anchor_of(Place::edges, fl.left, fl.right, x0[r], x1[r], false, side) &&
                             (side == fl.left || side == fl.right);
        if (hiding && at_side) {
            d.index_count = 0;
            continue;
        }
        const float scale = sizing && at_side ? size : 1.0f;
        if (!squeezing && !moved && scale == 1.0f) continue;
        float about_x = 0, about_y = 0;  // where it shrinks to, as moved and squeezed already
        if (scale != 1.0f) {
            const float level = 0.5f * (y0[r] + y1[r]), height = fl.bottom - fl.top;
            about_x = at + (side - at) * k + dx;
            about_y = (level < fl.top + height / 3 ? fl.top : level > fl.bottom - height / 3 ? fl.bottom : level) + dy;
        }
        if (fl.clip) {  // the pane's clip goes with it (to whole EFB pixels, the scissor's unit)
            const int32_t sl = int32_t(std::lround(at + (float(d.scissor[0]) - at) * k + dx));
            const int32_t sr = int32_t(std::lround(at + (float(d.scissor[0] + d.scissor[2]) - at) * k + dx));
            d.scissor[0] = sl, d.scissor[2] = std::max(int32_t(1), sr - sl);
            d.scissor[1] += int32_t(std::lround(dy));
            if (scale != 1.0f)
                for (unsigned a = 0; a < 2; ++a) {
                    const float about = a ? about_y : about_x;
                    const int32_t from = int32_t(std::lround(about + (float(d.scissor[a]) - about) * scale));
                    const int32_t to = int32_t(std::lround(about + (float(d.scissor[a] + d.scissor[a + 2]) - about) * scale));
                    d.scissor[a] = from, d.scissor[a + 2] = std::max(int32_t(1), to - from);
                }
        }
        const float anchor = fl.sign * ((at - d.viewport[0]) / d.viewport[2] * 2 - 1);  // in clip space, before the flip
        // The move in clip space: x = vx + (sign c + 1) vw / 2, y = vy + (1 - flip c) vh / 2.
        const float cdx = fl.sign * 2 * dx / d.viewport[2], cdy = -fl.flip * 2 * dy / d.viewport[3];
        const auto same = std::find_if(made.begin(), made.end(), [&](const Made& m) {
            return m.from == d.state && m.anchor == anchor && m.dx == cdx && m.dy == cdy && m.about_x == about_x && m.about_y == about_y;
        });
        if (same != made.end()) {
            d.state = same->to;
            continue;
        }
        const uint32_t to = uint32_t(f.states.size());
        gx::State placed = f.states[d.state];
        float* row = placed.projection[0];
        for (unsigned c = 0; c < 4; ++c) row[c] *= k;
        row[3] += anchor * (1 - k) + cdx;  // (flat drawing: orthographic, w is 1)
        placed.projection[1][3] += cdy;
        if (scale != 1.0f) {  // (every part at a side by the same scale)
            const float cx = fl.sign * ((about_x - d.viewport[0]) * 2 / d.viewport[2] - 1), cy = fl.flip * (1 - (about_y - d.viewport[1]) * 2 / d.viewport[3]);
            for (unsigned c = 0; c < 4; ++c) row[c] *= scale, placed.projection[1][c] *= scale;
            row[3] += cx * (1 - scale), placed.projection[1][3] += cy * (1 - scale);
        }
        f.states.push(placed);
        // A placed HUD state is still the same recorded state, with only its
        // projection changed. Keep the parallel metadata complete: the blender
        // refuses a frame with missing state information.
        if (d.state < f.state_info.size()) {
            const gx::StateInfo info = f.state_info[d.state];
            f.state_info.push_back(info);
        }
        made.push_back({d.state, to, anchor, cdx, cdy, about_x, about_y});
        d.state = to;
    }
}

}  // namespace mkdd::hud
