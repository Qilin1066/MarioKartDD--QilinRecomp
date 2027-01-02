// Interpolation and widened HUD integration without a window, GPU or game data.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <tuple>
#include <limits>
#include <vector>
#include <thread>
#include "hud.hpp"
#include "between_clock.hpp"
#include "interp.hpp"

namespace mkdd::mtxtag {
bool tagged_matrices = false;
bool installed() { return tagged_matrices; }
}  // namespace mkdd::mtxtag

namespace {
namespace gx = mkdd::gx;
namespace interp = mkdd::interp;
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}
// A picture into `out`; and the same one made second into a buffer that holds another of its pair (its
// states not copied again): the same bytes.
void picture(interp::Blender& b, const gx::Frame& cur, float phase, std::vector<gx::State>& out) {
    std::vector<gx::State> kept(out.size());
    uint64_t held = 0;
    b.states(cur, 0.25f, kept.data(), &held);
    b.states(cur, phase, kept.data(), &held);
    b.states(cur, phase, out.data());
    check(std::memcmp(kept.data(), out.data(), cur.states.size() * sizeof(gx::State)) == 0, "a second picture into the same buffer is a whole one");
    // In parts, each once: what each state then has is what it has whole.
    const size_t n = cur.states.size();
    constexpr size_t kMatrices = offsetof(gx::State, postmtx), kLights = offsetof(gx::State, bp) - offsetof(gx::State, lights);
    std::vector<uint32_t> matrices(n), lights(n);
    std::vector<uint8_t> parts;
    for (size_t i = 0; i < n; ++i) {
        const gx::State own = cur.states[i];
        const auto place = [&](bool repeats, std::vector<uint32_t>& at, const void* from, size_t bytes) {
            if (repeats) return void(at[i] = at[i - 1]);
            at[i] = uint32_t(parts.size());
            parts.resize(parts.size() + bytes);
            std::memcpy(parts.data() + at[i], from, bytes);
        };
        place(b.repeats(i) & interp::Blender::kMatrices, matrices, &own.posmtx, kMatrices);
        place(b.repeats(i) & interp::Blender::kLights, lights, &own.lights, kLights);
    }
    b.parts(cur, 0.25f, parts.data(), matrices, lights);
    if (phase < 1.0f) b.parts(cur, phase, parts.data(), matrices, lights);
    bool same = true;
    for (size_t i = 0; i < n && phase < 1.0f; ++i)
        same = same && std::memcmp(parts.data() + matrices[i], out[i].posmtx, kMatrices) == 0 && std::memcmp(parts.data() + lights[i], out[i].lights, kLights) == 0;
    check(same, "a picture's parts, each written once, are its whole states'");
}
void pal_frame_pacing() {
    constexpr double pal = 50.0, ntsc = 60000.0 / 1001.0;
    constexpr uint64_t arrived = 100'000'000;
    mkdd::mtxtag::tagged_matrices = true;
    interp::set_frame_rate(mkdd::FrameRate::display, 60.0);
    check(interp::between_frames(pal) && !interp::between_frames(ntsc),
          "a 60 Hz screen can blend a 50 Hz PAL field while NTSC stays at its own cadence");
    interp::BetweenClock field;
    field.frame(arrived, 1e9 / pal);
    check(interp::steps(pal) == 0 && std::fabs(field.phase(arrived, arrived, 1e9 / pal, 0) - 1.0 / 64) < 1e-9 &&
              std::fabs(field.phase(arrived + 17'000'000, arrived + 17'000'000, 1e9 / pal, 0) - 0.85) < 1e-9 &&
              field.phase(arrived + 20'000'000, arrived + 20'000'000, 1e9 / pal, 0) == 1.0,
          "PAL interpolation runs for the full 20 ms field");
    interp::set_frame_rate(mkdd::FrameRate::display, 100.0);
    check(interp::steps(pal) == 2 && interp::steps(ntsc) == 0, "a 100 Hz display uses two even phases for a PAL field");
    interp::set_frame_rate(mkdd::FrameRate::display, 50.0);
    check(!interp::between_frames(pal), "a 50 Hz display shows each PAL frame as it arrives");
    interp::set_frame_rate(mkdd::FrameRate::custom, 45.0);
    check(interp::between_frames(60.0) && interp::custom(), "a number of the player's own below the game's rate");
    interp::set_frame_rate(mkdd::FrameRate::custom, 60.0);
    check(!interp::between_frames(59.94), "one that comes to the game's rate: its frames as they come");
    interp::set_frame_rate(mkdd::FrameRate::unlimited, 0.0);
    check(interp::between_frames(pal), "unlimited interpolation can run without a known display rate");
    interp::set_frame_rate(mkdd::FrameRate::original, 0.0);
    mkdd::mtxtag::tagged_matrices = false;
}
// A minute on a display at `hz` with vsync: the loop comes round after each vblank, takes a frame finished by
// then, and its picture is seen at the next. The game finishes its frames up to `jitter_ms` early or late.
struct Watched {
    double worst = 0;       // the largest difference between a step of the game's time and the display's own, in ticks
    double off = 0;         // the steps' usual difference (root mean square)
    unsigned repeated = 0;  // pictures at the same moment as the one before
    unsigned own = 0;       // pictures that are a frame itself (nothing drawn)
    unsigned pictures = 0;
};
Watched watch(double hz, double jitter_ms, unsigned steps) {
    constexpr double tick = 1001.0 / 60000.0 * 1e9;
    const double refresh = steps ? tick / steps : 1e9 / hz;
    interp::BetweenClock clock;
    interp::SeenAt seen_at;
    Watched w;
    uint32_t random = 1;
    const auto finished = [&](int64_t n) {
        random = random * 1664525u + 1013904223u;
        return 1e9 + double(n) * tick + (double(random >> 16) / 65535.0 * 2 - 1) * jitter_ms * 1e6;
    };
    int64_t newest = -1;
    double next = finished(0), before = 0;
    for (unsigned k = 0; k < unsigned(60 * hz); ++k) {
        const double vblank = 1e9 + double(k) * refresh + 0.3e6;
        while (next <= vblank) clock.frame(uint64_t(next), tick), next = finished(++newest + 1);
        if (newest < 0) continue;
        const uint64_t seen = seen_at(uint64_t(vblank + refresh), uint64_t(refresh));
        const double phase = clock.phase(uint64_t(vblank), seen, tick, steps), shown = double(newest) + phase;
        if (k > unsigned(hz)) {  // (settled within a second)
            const double off = std::fabs(shown - before - refresh / tick);
            w.worst = std::max(w.worst, off), w.off += off * off, ++w.pictures;
            w.repeated += shown - before < 1e-6, w.own += phase == 1.0;
        }
        before = shown;
    }
    w.off = std::sqrt(w.off / w.pictures);
    return w;
}
void even_pictures() {
    char text[160];
    const auto say = [&](double hz, const Watched& w) {
        std::snprintf(text, sizeof text, "%.0f Hz: steps off by %.3f of a tick usually, %.3f at worst; %u of %u repeated", hz, w.off, w.worst, w.repeated, w.pictures);
        return text;
    };
    for (const double hz : {90.0, 100.0, 144.0, 165.0}) {
        const Watched still = watch(hz, 0, 0), lively = watch(hz, 1.5, 0);
        check(still.worst < 0.02 && still.repeated == 0, say(hz, still));
        check(lively.off < 0.05 && lively.repeated < lively.pictures / 200, say(hz, lively));
    }
    for (const unsigned n : {2u, 3u, 4u}) {
        const Watched w = watch(59.94 * n, 0.2, n), lively = watch(59.94 * n, 1.5, n);
        check(w.worst < 1e-6 && w.repeated == 0 && w.own >= w.pictures / n - 1, say(59.94 * n, w));
        check(lively.repeated < lively.pictures / 200, say(59.94 * n, lively));  // (found one look late in some ticks)
    }
    // The loop twice round between two vblanks, then not at all: each picture still has a refresh of its own.
    interp::SeenAt seen;
    const uint64_t p = 7'000'000;
    check(seen(100 * p, p) == 100 * p && seen(100 * p, p) == 101 * p && seen(102 * p, p) == 102 * p && seen(102 * p + 9, p) == 103 * p && seen(120 * p, p) == 120 * p,
          "pictures queued for the display are seen one a vblank");
    // A machine that manages every second frame: the pictures move evenly over both ticks.
    for (const unsigned n : {0u, 2u}) {
        interp::BetweenClock half;
        const double tick = 1e9 / 60, refresh = n ? tick / 2 : 1e9 / 144;
        double next = 1e9, before = 0, worst = 0;
        int newest = -1;
        for (int i = 0; i < 1000; ++i) {
            const double look = 1e9 + i * refresh + 3e5;
            while (next <= look) half.frame(uint64_t(next), tick), next += 2 * tick, ++newest;
            const double shown = newest + half.phase(uint64_t(look), uint64_t(look + refresh), tick, n);
            if (i > 300) worst = std::max(worst, std::fabs(shown - before - refresh / (2 * tick)));
            before = shown;
        }
        check(worst < 0.02, "a machine that manages every second frame moves evenly");
    }
    // A game slower than its rate, and a stop: the newest frame's tick never lies long before it.
    interp::BetweenClock slow;
    const double tick = 1e9 / 60;
    uint64_t at = 1'000'000'000;
    for (int i = 0; i < 100; ++i) slow.frame(at += 21'000'000, tick);
    check(slow.phase(at, at, tick, 0) < 0.35, "a game at 48 frames a second: a new frame starts near the one before it");
    slow.frame(at += 900'000'000, tick);
    check(slow.phase(at, at, tick, 0) < 0.02, "after a stop the beat starts afresh");
    check(interp::whole_refreshes(240, 120) == 2 && interp::whole_refreshes(144, 100) == 0 && interp::whole_refreshes(143.98, 72) == 2 && interp::whole_refreshes(0, 60) == 0,
          "which rates are every few refreshes");
    uint64_t present = 50 * p + 6'900'000;  // on a vblank, nearly
    for (int i = 0; i < 200; ++i) present = interp::off_the_vblank(present + 2 * p + 1'000, 0, p);
    const uint64_t in = present % p;
    check(in > p / 8 && in < p * 3 / 8, "presents every second refresh settle well inside one");
}
void identity(float* m) {
    std::fill(m, m + 12, 0.0f);
    m[0] = m[5] = m[10] = 1.0f;
}
gx::StateInfo info(uint16_t view, uint32_t load = gx::kNoLoad) {
    gx::StateInfo i{};
    std::fill(std::begin(i.load), std::end(i.load), gx::kNoLoad);
    i.view = view;
    i.load[0] = load;
    return i;
}
void add_view(gx::Frame& f) {
    gx::View v{};
    identity(v.m);
    v.has_projection = true;
    v.projection[0] = v.projection[2] = 2.0f;
    v.projection[4] = -1.0f / 399.0f;
    v.projection[5] = -400.0f / 399.0f;
    f.views.push_back(v);
}
void add_model(gx::Frame& f, uint16_t view, float x) {
    gx::Load l{};
    l.tag = 0x80001000u;
    l.view = view;
    identity(l.mv);
    l.mv[3] = x;
    gx::State s{};
    std::memcpy(s.posmtx, l.mv, sizeof l.mv);
    s.nrmmtx[0][0] = s.nrmmtx[1][1] = s.nrmmtx[2][2] = 1.0f;
    const auto& p = f.views[view].projection;
    s.projection[0][0] = p[0], s.projection[1][1] = p[2];
    s.projection[2][2] = p[4], s.projection[2][3] = p[5];
    s.projection[3][2] = -1.0f;
    f.state_info.push_back(info(view, uint32_t(f.loads.size())));
    f.loads.push_back(l);
    f.states.push(s);
}
void add_hud(gx::Frame& f, float x0 = 20, float y0 = 20, float x1 = 100, float y1 = 60,
             int top = 0, int height = 480) {
    gx::State s{};
    s.posmtx[0][0] = s.posmtx[1][1] = s.posmtx[2][2] = 1;
    s.projection[0][0] = 2.0f / 640;
    s.projection[0][3] = -1;
    s.projection[1][1] = 2.0f / 480;
    s.projection[1][3] = -1;
    s.projection[3][3] = 1;
    s.pixel_center[0] = s.pixel_center[1] = 1;
    gx::Draw d{};
    d.state = uint32_t(f.states.size());
    d.direct = 1;
    d.index_count = 3;
    d.first_index = uint32_t(f.vertices.size());
    d.viewport[2] = 640, d.viewport[3] = 480;
    d.scissor[1] = top, d.scissor[2] = 640, d.scissor[3] = height;
    f.states.push(s);
    f.state_info.push_back(info(gx::kNoView));
    f.vertices.resize(f.vertices.size() + 3);
    const float xy[3][2] = {{x0, y0}, {x1, y0}, {x0, y1}};
    for (unsigned i = 0; i < 3; ++i) {
        auto& v = f.vertices[d.first_index + i];
        v = {};
        v.pos[0] = xy[i][0], v.pos[1] = xy[i][1];
    }
    f.packets.push_back({gx::Packet::kDraw, uint32_t(f.draws.size())});
    f.draws.push_back(d);
}
// A camera's step is weighed against its step in the pair just before only: after frames that
// weren't paired, a step that would be a cut with none known before is one, whatever an older
// pair's step was (a camera stepping 1 a tick, then 5 four frames on: 5 is beyond the 1.56 of
// the far distance, and under six times the old step).
void skipped_frames() {
    gx::Frame f[4];
    const float eye[4] = {0.0f, 1.0f, 10.0f, 15.0f};
    for (unsigned i = 0; i < 4; ++i) {
        add_view(f[i]);
        f[i].views[0].m[3] = -eye[i];
        add_model(f[i], 0, 0);
        f[i].serial = i + 1;
    }
    interp::Blender b;
    const bool first = b.pair(f[0], f[1]);
    const uint32_t first_cuts = b.counts().cuts;
    b.pair(f[2], f[3]);
    check(first && first_cuts == 0 && b.counts().cuts == 1, "a camera's step after frames not paired is weighed as the first one");
}
float widening = 1;
void widened_interpolation() {
    mkdd::hud::set_widening_source([] { return widening; });
    for (float w : {4.0f / 3, 16.0f / 9, 8.0f / 3})
        for (auto place : {mkdd::hud::Place::edges, mkdd::hud::Place::middle}) {
            widening = w;
            mkdd::hud::set_place(place);
            gx::Frame prev, cur;
            add_view(prev), add_view(cur);
            add_model(prev, 0, 0), add_model(cur, 0, 0.5f);
            add_hud(prev), add_hud(cur);
            mkdd::hud::place(prev), mkdd::hud::place(cur);
            check(cur.draws[0].state >= 2, "widening created a separate HUD state");
            check(cur.state_info.size() == cur.states.size(), "HUD states retain interpolation metadata");
            interp::Blender b;
            const bool paired = b.pair(prev, cur);
            check(paired && b.counts().paired == 1, "widescreen and interpolation work together");
            if (!paired) continue;
            std::vector<gx::State> out(cur.states.size());
            picture(b, cur, 0.5f, out);
            check(std::fabs(out[0].posmtx[0][3] - 0.25f) < 1e-5f, "model moves halfway in a widened frame");
            const auto hud_state = cur.states[cur.draws[0].state];
            check(std::memcmp(&hud_state, &out[cur.draws[0].state], sizeof hud_state) == 0, "interpolation leaves the placed HUD unchanged");
        }
    widening = 1;
    mkdd::hud::set_widening_source(nullptr);
}
void independent_views() {
    // One of player one's two identically tagged objects disappears. Player two's
    // object must still pair, regardless of the other view's visibility.
    for (uint16_t players : {uint16_t(2), uint16_t(4)}) {
        gx::Frame prev, cur;
        for (uint16_t v = 0; v < players; ++v) add_view(prev), add_view(cur);
        for (uint16_t v = 0; v < players; ++v) {
            add_model(prev, v, float(v));
            if (v == 0) add_model(prev, v, 0.8f);
            add_model(cur, v, float(v) + 0.2f);
        }
        interp::Blender b;
        check(b.pair(prev, cur), "split-screen frames can blend");
        check(b.counts().paired == players - 1u && b.counts().alone == 1, "visibility changes affect only their own player");
        std::vector<gx::State> out(cur.states.size());
        picture(b, cur, 0.5f, out);
        for (uint16_t v = 1; v < players; ++v)
            check(std::fabs(out[v].posmtx[0][3] - (float(v) + 0.1f)) < 1e-5f, "other players' objects keep moving smoothly");
        picture(b, cur, 1.0f, out);
        const auto own = cur.states[1];
        check(std::memcmp(&own, &out[1], sizeof own) == 0, "phase one remains the exact real frame");
    }
}

void split_hud_boundary() {
    widening = 4.0f / 3;
    mkdd::hud::set_widening_source([] { return widening; });
    mkdd::hud::set_place(mkdd::hud::Place::edges);
    gx::Frame f;
    // Both sprites extend beyond their own player's scissor. Their unclipped
    // bounds overlap vertically and are close horizontally, but they are not
    // pieces of one player's line of text.
    add_hud(f, 100, 210, 200, 250, 0, 240);
    add_hud(f, 210, 220, 310, 260, 240, 240);
    mkdd::hud::place(f);
    const auto upper = f.states[f.draws[0].state], lower = f.states[f.draws[1].state];
    const float k = 1.0f / widening;
    check(std::fabs(upper.projection[0][3] + 1.0f) < 1e-5f, "upper player's HUD keeps its own left anchor");
    check(std::fabs(lower.projection[0][3] - (-k - 0.1875f * (1 - k))) < 1e-5f,
          "lower player's HUD keeps its own centre anchor");
    mkdd::hud::set_widening_source(nullptr);
}

void hud_copy_visibility() {
    widening = 4.0f / 3;
    mkdd::hud::set_widening_source([] { return widening; });
    mkdd::hud::set_place(mkdd::hud::Place::edges);
    const auto placed = [](int copy_y, bool filter_above, bool clamp_above, bool split) {
        gx::Frame f;
        add_hud(f, 80, 210, 150, split ? 270.0f : 240.0f, 0, split ? 240 : 480);
        gx::Copy& copy = f.copies.emplace_back();
        copy.src[0] = 80, copy.src[1] = copy_y, copy.src[2] = 80, copy.src[3] = 16;
        copy.filter[0] = filter_above ? 16 : 0;
        copy.clamp_top = clamp_above;
        f.packets.push_back({gx::Packet::kCopy, 0});
        mkdd::hud::place(f);
        return f.draws[0].state != 0;
    };
    check(placed(246, false, false, true), "a copy overlapping only clipped HUD geometry does not suppress placement");
    check(!placed(228, false, false, true), "a copy inside the HUD's visible bounds still suppresses placement");
    check(!placed(240, true, false, false), "an unclamped texture filter can read the last visible HUD row");
    check(placed(240, true, true, false), "a filter clamped to its rectangle cannot read the adjacent HUD row");
    mkdd::hud::set_widening_source(nullptr);
}

void clipped_world_marker() {
    widening = 4.0f / 3;
    mkdd::hud::set_widening_source([] { return widening; });
    mkdd::hud::set_follows_world([](const gx::Frame&, const gx::Draw&) { return true; });
    mkdd::hud::set_place(mkdd::hud::Place::edges);
    gx::Frame f;
    add_hud(f, 540, 80, 650, 160);
    auto& draw = f.draws[0];
    draw.scissor[0] = 550, draw.scissor[1] = 60, draw.scissor[2] = 60, draw.scissor[3] = 120;
    mkdd::hud::place(f);
    const auto& placed = f.states[draw.state];
    constexpr float center = 595;  // the center of the original mark, outside the crop's center
    const float actual_center = placed.projection[0][0] * center + placed.projection[0][3];
    check(draw.state != 0 && std::fabs(actual_center - (center / 320 - 1)) < 1e-5f,
          "a clipped world marker stays over its original world position when squeezed");
    mkdd::hud::set_follows_world(nullptr);
    mkdd::hud::set_widening_source(nullptr);
}

void countdown_overlay() {
    widening = 4.0f / 3;
    mkdd::hud::set_widening_source([] { return widening; });
    mkdd::hud::set_place(mkdd::hud::Place::edges);
    for (float end : {430.0f, 470.0f, 560.0f}) {
        gx::Frame f;
        // The track and a character icon share the right anchor. A large
        // countdown animation overlaps both, but belongs to the centre.
        add_hud(f, 460, 160, 620, 360);
        add_hud(f, 500, 220, 524, 244);
        add_hud(f, 220, 180, end, 300);
        mkdd::hud::place(f);
        const float right = 1.0f - 2.0f / widening;
        for (unsigned i : {0u, 1u})
            check(std::fabs(f.states[f.draws[i].state].projection[0][3] - right) < 1e-5f,
                  "countdown overlap does not change the map or its icon's right anchor");
        const float k = 1.0f / widening, centre = (220 + end) / 640 - 1;
        check(std::fabs(f.states[f.draws[2].state].projection[0][3] - (-k + centre * (1 - k))) < 1e-5f,
              "the map does not pull the countdown away from its own centre");
    }
    mkdd::hud::set_place(mkdd::hud::Place::middle);
    gx::Frame f;
    add_hud(f, 0, 100, 220, 140);
    add_hud(f, 220, 100, 440, 140);
    add_hud(f, 440, 100, 640, 140);
    mkdd::hud::place(f);
    for (const auto& d : f.draws)
        check(std::fabs(f.states[d.state].projection[0][0] - 2.0f / (640 * widening)) < 1e-5f,
              "a full-width group of HUD sprites remains squeezed in middle placement");
    mkdd::hud::set_widening_source(nullptr);
}

void materials(gx::Frame& f, float a, float b) {
    auto s = f.states[0];
    f.states.clear();
    s.posmtx[30][0] = s.posmtx[31][1] = s.posmtx[32][2] = 1.0f;
    s.posmtx[30][3] = a;
    s.bp[0x94 / 4][0x94 % 4] = 0x100;
    f.states.push(s);
    s.posmtx[30][3] = b;
    s.bp[0x94 / 4][0x94 % 4] = 0x200;
    f.states.push(s);
    f.state_info.push_back(f.state_info[0]);
}

void texture_materials() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    materials(prev, 0.1f, 0.2f);
    materials(cur, 0.12f, 0.22f);
    interp::Blender b;
    check(b.pair(prev, cur), "multi-material frames pair");
    std::vector<gx::State> out(cur.states.size());
    picture(b, cur, 0.5f, out);
    check(std::fabs(out[0].posmtx[30][3] - 0.11f) < 1e-5f, "first material scrolls from its own previous state");
    check(std::fabs(out[1].posmtx[30][3] - 0.21f) < 1e-5f, "second material never scrolls from the first material");
    const auto first = cur.states[0];
    // A changed material count cannot be matched by ordinal.
    const auto only = cur.states[1];
    cur.states.clear();
    cur.states.push(only);
    cur.state_info.resize(1);
    b.pair(prev, cur);
    picture(b, cur, 0.5f, out);
    check(out[0].posmtx[30][3] == 0.22f, "ambiguous material counts keep the new texture transform");
    cur.states.push(first);
    cur.state_info.push_back(cur.state_info[0]);
    b.pair(prev, cur);
    picture(b, cur, 0.5f, out);
    check(out[0].posmtx[30][3] == 0.22f && out[1].posmtx[30][3] == 0.12f,
          "reordered image bindings never blend different materials");
}

// States that share their texture matrices (the blocks of the frame they lie in): prepared once, each state blended
// all the same; not one of them whose texture coordinates are made otherwise now, nor what lies between.
void shared_texture_matrices() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    const auto fill = [](gx::Frame& f, float scroll, bool changed) {
        gx::State s = f.states[0];
        f.states.clear();
        for (uint32_t i = 0; i < 6; ++i) {
            s.posmtx[33][3] = i < 4 ? scroll : 2 * scroll;  // two sets of matrices, the first four states' and the last two's
            s.bp[0x94 / 4][0x94 % 4] = 0x100 + i;           // another texture each
            s.texdims[0][2] = changed && i == 2 ? 128 : 64;
            f.states.push(s);
            if (i) f.state_info.push_back(f.state_info[0]);
        }
    };
    interp::Blender b;
    for (unsigned round = 0; round < 3; ++round) {  // (again with other values where the last pair's lay)
        const float from = 0.1f + 0.01f * float(round), to = from + 0.02f;
        prev.state_info.resize(1), cur.state_info.resize(1);
        fill(prev, from, false), fill(cur, to, true);
        check(b.pair(prev, cur), "frames with shared texture matrices pair");
        std::vector<gx::State> out(cur.states.size());
        picture(b, cur, 0.5f, out);
        bool all = true;
        for (uint32_t i = 0; i < 6; ++i) {
            const float times = i < 4 ? 1.0f : 2.0f, want = i == 2 ? to : times * (from + 0.01f);
            all &= std::fabs(out[i].posmtx[33][3] - want) < 1e-5f;
        }
        check(all, "each state with shared texture matrices scrolls, but for the one made otherwise");
        check(b.counts().textures == 5, "and each is counted");
    }
}

void recorded_shape() {
    mkdd::hud::set_widening_source([] { return widening; });
    mkdd::hud::set_place(mkdd::hud::Place::stretched);
    gx::Frame wide, menu;
    widening = 2;
    mkdd::hud::place(wide);  // no HUD and stretched still need shape metadata
    widening = 1;
    mkdd::hud::place(menu);
    check(wide.widening == 2 && menu.widening == 1, "queued frames retain independent shapes");
    check(std::fabs(wide.aspect() - 8.0f / 3) < 1e-6f, "an older frame keeps its own presentation aspect");
    add_view(wide), add_view(menu);
    add_model(wide, 0, 0), add_model(menu, 0, 0.2f);
    interp::Blender b;
    check(!b.pair(wide, menu), "aspect changes never blend incompatible projections");
    wide.clear();
    check(wide.widening == 1, "recycled frames reset their shape");
    mkdd::hud::set_widening_source(nullptr);
}

void perspective_overlay() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    // A moving world camera alongside a screen-space perspective pass.
    cur.views[0].m[3] = 0.2f;
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    add_model(cur, 0, 12);
    cur.loads[1].tag = 0x80002000u; // a newly appearing UI element, with its own load
    const auto world = cur.states[0];
    auto overlay = cur.states[1];
    overlay.projection[0][0] *= 2;
    overlay.posmtx[0][3] = 12;
    overlay.lights[0].pos[0] = 7;
    cur.states.clear(); cur.states.push(world); cur.states.push(overlay);
    interp::Blender b;
    check(b.pair(prev, cur), "world geometry still pairs beside a perspective overlay");
    std::vector<gx::State> out(cur.states.size());
    picture(b, cur, 0.5f, out);
    check(std::fabs(out[0].posmtx[0][3] - 0.1f) < 1e-5f, "the world camera still interpolates");
    check(std::memcmp(&overlay, &out[1], sizeof overlay) == 0,
          "a separate perspective overlay keeps its matrices, lights and projection");
}

void changed_texgen() {
    for (unsigned mode = 0; mode < 4; ++mode) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
        materials(prev, 0.1f, 0.2f), materials(cur, 0.12f, 0.22f);
        auto s = cur.states[0];
        if (mode == 0) s.xf[2][0] = 1;
        if (mode == 1) s.xf[4][0] = 1;
        if (mode == 2) s.texdims[0][2] = 128;
        if (mode == 3) s.postmtx[0][3] = 0.5f;
        const auto other = cur.states[1];
        cur.states.clear(); cur.states.push(s); cur.states.push(other);
        interp::Blender b;
        check(b.pair(prev, cur), "changed texgen does not disrupt model interpolation");
        std::vector<gx::State> out(cur.states.size());
        picture(b, cur, 0.5f, out);
        check(out[0].posmtx[30][3] == 0.12f, "a changed texture coordinate system keeps its new transform");
        check(std::fabs(out[1].posmtx[30][3] - 0.21f) < 1e-5f, "an unaffected material still scrolls smoothly");
    }
}

void invalid_view_transform() {
    const auto check_transform = [](unsigned index, float value, const char* what) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        prev.views[0].m[index] = value;
        add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
        add_view(prev), add_view(cur);
        add_model(prev, 1, 0), add_model(cur, 1, 0.2f);
        interp::Blender b;
        const bool paired = b.pair(prev, cur);
        std::vector<gx::State> out(cur.states.size());
        picture(b, cur, 0.5f, out);
        const gx::State clean = cur.states[0];
        check(paired && b.counts().cuts == 1 && std::memcmp(&out[0], &clean, sizeof clean) == 0, what);
        check(std::fabs(out[1].posmtx[0][3] - 0.1f) < 1e-5f, "a valid camera still blends beside a cut view");
    };
    check_transform(5, 2.0f, "a camera scaled along Y cuts cleanly");
    check_transform(10, 0.5f, "a camera scaled along Z cuts cleanly");
    check_transform(3, std::numeric_limits<float>::quiet_NaN(), "an invalid camera translation cannot contaminate a new frame");
}

void projection_signed_zero() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    cur.views[0].projection[0] = 2.4f;
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    gx::State state = cur.states[0];
    state.projection[0][2] = -0.0f;
    state.projection[1][2] = -0.0f;
    cur.states.clear();
    cur.states.push(state);
    check(interp::scene_state(cur, 0), "signed zero in projection offsets still identifies the scene");
    interp::Blender b;
    check(b.pair(prev, cur), "the model load pairs across equivalent projection offsets");
    b.states(cur, 0.5f, &state);
    check(std::fabs(state.posmtx[0][3] - 0.1f) < 1e-5f && std::fabs(state.projection[0][0] - 2.2f) < 1e-5f,
          "the model and field of view both interpolate when offsets differ only by zero sign");
}

void jump_with_new_projection() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 30);
    prev.views[0].has_projection = false;
    interp::Blender b;
    const bool paired = b.pair(prev, cur);
    gx::State state;
    b.states(cur, 0.5f, &state);
    check(paired && b.counts().jumped == 1 && state.posmtx[0][3] == 30.0f,
          "the new view's depth still prevents blending a model jump when the older projection is missing");
}

float twice_wide() { return 2; }
bool follows_world(const gx::Frame&, const gx::Draw&) { return true; }
void callback_handoff() {
    mkdd::hud::set_place(mkdd::hud::Place::edges);
    std::atomic<bool> start{false};
    std::thread setter([&] {
        while (!start.load(std::memory_order_acquire)) {}
        for (unsigned i = 0; i < 20000; ++i) {
            mkdd::hud::set_widening_source(i & 1 ? twice_wide : nullptr);
            mkdd::hud::set_follows_world(i & 1 ? follows_world : nullptr);
        }
    });
    start.store(true, std::memory_order_release);
    bool valid = true;
    for (unsigned i = 0; i < 20000; ++i) {
        gx::Frame f;
        add_hud(f);
        mkdd::hud::place(f);
        valid = valid && (f.widening == 1 || f.widening == 2);
    }
    setter.join();
    check(valid, "callback changes use one valid snapshot for each frame");
    mkdd::hud::set_widening_source(nullptr);
    mkdd::hud::set_follows_world(nullptr);
}

// The pose maths the Blender pairs matrices with (parts_of, slerp, matrix_of), through
// interp::blend_matrix: a turning, scaled model keeps its size between frames (an element-wise
// blend would shrink it by up to 29% at a quarter turn), a mirrored one stays mirrored, a sheared
// one goes from the first matrix to the second, and a flat one is blended element by element.
void pose_maths() {
    const auto close_to = [](const float* a, const float* b, float tolerance = 1e-4f) {
        for (int i = 0; i < 12; ++i)
            if (!(std::fabs(a[i] - b[i]) <= tolerance)) return false;
        return true;
    };
    float a[12], b[12], out[12];
    identity(a);
    a[0] = a[5] = a[10] = 2.0f;                                              // scaled by 2
    const float turned[12] = {0, -2, 0, 10, 2, 0, 0, 0, 0, 0, 2, 0};         // a quarter turn about z, and 10 along x
    std::copy(turned, turned + 12, b);
    interp::blend_matrix(a, b, 0.0f, out);
    check(close_to(out, a), "blend_matrix: t 0 is the first matrix");
    interp::blend_matrix(a, b, 1.0f, out);
    check(close_to(out, b), "blend_matrix: t 1 is the second");
    interp::blend_matrix(a, b, 0.5f, out);
    const float r = 2.0f * std::sqrt(0.5f);
    const float half[12] = {r, -r, 0, 5, r, r, 0, 0, 0, 0, 2, 0};
    check(close_to(out, half), "blend_matrix: halfway is an eighth of a turn at the same scale, halfway along");
    float mirrored[12];
    identity(mirrored);
    mirrored[10] = -1.0f;
    mirrored[7] = 3.0f;
    interp::blend_matrix(mirrored, mirrored, 0.5f, out);
    check(close_to(out, mirrored), "blend_matrix: a mirrored matrix stays mirrored");
    float sheared[12];
    identity(sheared);
    sheared[1] = 0.5f;  // x's axis leans into y's: no rotation describes it
    interp::blend_matrix(sheared, b, 0.0f, out);
    check(close_to(out, sheared), "blend_matrix: t 0 is the first matrix, sheared");
    interp::blend_matrix(b, sheared, 1.0f, out);
    check(close_to(out, sheared), "blend_matrix: t 1 is the second, sheared");
    float flat[12], linear[12];
    std::copy(sheared, sheared + 12, flat);
    flat[10] = 0;
    interp::blend_matrix(flat, b, 0.25f, out);
    for (int i = 0; i < 12; ++i) linear[i] = flat[i] + (b[i] - flat[i]) * 0.25f;
    check(close_to(out, linear), "blend_matrix: a flat matrix is blended element by element");
}

// The game's angle for a wheel goes from up to 3.14 radians back to 0: the wheel is turned on to
// the half turn, which looks the same, not back. Only a load told to be a wheel, and only then.
void wheel_angle_starts_again() {
    const auto wheel = [](float angle, float* m) {  // in a kart turned and scaled, with a mirrored width
        const float c = std::cos(angle), s = std::sin(angle), h = std::cos(0.4f), k = std::sin(0.4f);
        const float r[12] = {-h, k * s * 1.3f, k * c * 1.3f, 5, 0, c * 1.3f, -s * 1.3f, 1, k, h * s * 1.3f, h * c * 1.3f, -20};
        std::copy(r, r + 12, m);
    };
    const auto frame = [&](float angle, uint8_t context) {
        gx::Frame f;
        add_view(f);
        gx::State state{};
        float m[12];
        wheel(angle, m);
        std::copy(m, m + 12, state.posmtx[0]);
        // The reflection two karts' wheels have: from the normal, by the wheel's own matrix.
        for (int r = 0; r < 2; ++r)
            for (int c = 0; c < 3; ++c) state.posmtx[30 + r][c] = 0.5f * m[4 * r + c];
        state.projection[0][0] = f.views[0].projection[0], state.projection[1][1] = f.views[0].projection[2];
        state.projection[2][2] = f.views[0].projection[4], state.projection[2][3] = f.views[0].projection[5], state.projection[3][2] = -1;
        f.states.push(state);
        gx::StateInfo info;
        std::fill(std::begin(info.load), std::end(info.load), gx::kNoLoad);
        info.load[0] = 0, info.view = 0;
        f.state_info.push_back(info);
        gx::Load l{};
        l.tag = 0x80001000, l.context = context, l.view = 0;
        std::copy(m, m + 12, l.mv);
        f.loads.push_back(l);
        return f;
    };
    const auto close_to = [](const float* a, const float* b, float by = 1) {
        for (int i = 0; i < 12; ++i)
            if (!(std::fabs(a[i] - by * b[i]) < 1e-4f)) return false;
        return true;
    };
    const auto halfway = [&](float from, float to, uint8_t context, gx::State& out) {
        const gx::Frame prev = frame(from, context), cur = frame(to, context);
        interp::Blender b;
        check(b.pair(prev, cur) && b.counts().paired == 1, "the wheel pairs with itself");
        b.states(cur, 0.5f, &out);
    };
    gx::State out{};
    float want[12];
    for (const float sign : {1.0f, -1.0f}) {  // forwards and in reverse
        halfway(sign * 3.0f, 0, gx::kContextWheel, out);
        wheel(sign * (3.0f + 3.14159265f) / 2, want);
        check(close_to(out.posmtx[0], want), "a wheel whose angle starts again turns on, by what is left to half a turn");
        // (The blend of two matrices 8 degrees apart, entry by entry: within a quarter of a percent.)
        check(std::fabs(out.posmtx[30][1] - 0.5f * want[1]) < 3e-3f && std::fabs(out.posmtx[31][2] - 0.5f * want[6]) < 3e-3f,
              "and its reflection with it");
    }
    halfway(1.0f, 1.436f, gx::kContextWheel, out);
    wheel(1.218f, want);
    check(close_to(out.posmtx[0], want), "a wheel's ordinary step is as it was");
    halfway(3.0f, 0, gx::kContextNone, out);
    wheel(1.5f, want);
    check(close_to(out.posmtx[0], want), "anything else goes the short way round");
}

// A texture that turns about its middle (Yoshi's helicopter's rotor, 36 degrees a tick): the same
// texture turned part of the way, not one shrunk towards the middle; a scroll and a wrap as before.
void turning_texture() {
    const auto turned = [](float degrees, float m[2][4]) {  // the game's: about (0.5, 0.5), the texture twice as wide
        const float a = degrees * 3.14159265f / 180, c = std::cos(a), s = std::sin(a);
        const float r[2][4] = {{2 * c, -s, 0, 0.5f - c + 0.5f * s}, {2 * s, c, 0, 0.5f - s - 0.5f * c}};
        std::memcpy(m, r, sizeof r);
    };
    float a[2][4], b[2][4], out[2][4], want[2][4];
    bool kept = true;
    for (const float from : {0.0f, 72.0f, 216.0f, 324.0f})
        for (const float step : {12.0f, 36.0f, -36.0f}) {
            turned(from, a), turned(from + step, b);
            interp::TextureTurn turn{};
            if (!interp::texture_turn(a, b, turn)) {
                kept = false;
                continue;
            }
            for (const float t : {0.0f, 0.25f, 0.5f, 1.0f}) {
                interp::texture_turned(a, turn, t, out), turned(from + step * t, want);
                for (int i = 0; i < 8; ++i) kept &= std::fabs(out[i / 4][i % 4] - want[i / 4][i % 4]) < 1e-4f;
            }
        }
    check(kept, "a turning texture between frames is the same texture, turned part of the way");
    interp::TextureTurn turn{};
    turned(0, a), turned(0, b), b[0][3] += 0.1f;
    check(!interp::texture_turn(a, b, turn), "a scroll is no turn");
    turned(20, b), b[0][0] *= 1.2f;
    check(!interp::texture_turn(a, b, turn), "nor is a turn that stretches");
    turned(90, b);
    check(!interp::texture_turn(a, b, turn), "nor a quarter turn at once (a picture put for another)");
    turned(10, b), b[0][3] += 3;
    check(!interp::texture_turn(a, b, turn), "nor a turn about a point far off (a scroll wrapping under it)");
    turned(20, b), b[0][2] = 0.3f;
    check(!interp::texture_turn(a, b, turn), "nor a matrix that takes a normal");
}

// A kart's wheel as the game builds it: spin about the axle, a slight lean, a scale of the wheel's
// height and length but not its width, the kart's heading. The lean between the scale and the spin
// shears the matrix. Its size (the lengths of the rows, seen from the kart: spinning doesn't change
// them) must hold through the whole of any step.
void spinning_wheel() {
    const auto after = [](const float* a, const float* b, float* out) {  // the 3x3s, a after b
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) out[4 * i + j] = a[4 * i] * b[j] + a[4 * i + 1] * b[4 + j] + a[4 * i + 2] * b[8 + j];
            out[4 * i + 3] = 0;
        }
    };
    const auto wheel = [&](float spin, float lean, float scale, float heading, float mirror, bool tumbling, float* out) {
        const float turn[12] = {1, 0, 0, 0, 0, std::cos(spin), -std::sin(spin), 0, 0, std::sin(spin), std::cos(spin), 0};
        const float leans[12] = {std::cos(lean), -std::sin(lean), 0, 0, std::sin(lean), std::cos(lean), 0, 0, 0, 0, 1, 0};
        const float scales[12] = {mirror, 0, 0, 0, 0, scale, 0, 0, 0, 0, scale, 0};
        const float faces[12] = {std::cos(heading), 0, std::sin(heading), 0, 0, 1, 0, 0, -std::sin(heading), 0, std::cos(heading), 0};
        float a[12], b[12];
        if (tumbling) {  // the other way about: the turn is outside the scale
            after(scales, leans, a), after(turn, a, b);
        } else {
            after(leans, turn, a), after(scales, a, b);
        }
        after(faces, b, out);
    };
    bool kept = true, sized = true, ends = true;
    float smallest = 1;  // (what entry by entry would give, so the test is known to be of the case)
    for (const float scale : {1.061f, 1.1f, 1.33f, 1.55f})
        for (const float mirror : {1.0f, -1.0f})
            for (const bool tumbling : {false, true})
                for (const float step : {0.1f, 0.436f, 1.7f, -2.18f, 3.1f}) {
                    float a[12], b[12], out[12];
                    wheel(0.3f, 0.05f, scale, 0.7f, mirror, tumbling, a), wheel(0.3f + step, 0.05f, scale, 0.7f, mirror, tumbling, b);
                    const auto close_to = [&](const float* m) {
                        for (int i = 0; i < 12; ++i)
                            if (!(std::fabs(out[i] - m[i]) < 1e-4f)) return false;
                        return true;
                    };
                    interp::blend_matrix(a, b, 0.0f, out), ends &= close_to(a);
                    interp::blend_matrix(a, b, 1.0f, out), ends &= close_to(b);
                    for (int k = 0; k <= 16; ++k) {
                        const float t = float(k) / 16;
                        interp::blend_matrix(a, b, t, out);
                        // Exactly the same wheel turned part of the way.
                        float between[12];
                        wheel(0.3f + step * t, 0.05f, scale, 0.7f, mirror, tumbling, between);
                        kept &= close_to(between);
                        const auto volume = [](const float* m) {
                            return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
                        };
                        sized &= std::fabs(volume(out) / volume(a) - 1) < 1e-3f;
                        float height = 0, whole = 0;
                        for (int j = 0; j < 3; ++j) {
                            const float mid = a[4 + j] + (b[4 + j] - a[4 + j]) * t;
                            height += mid * mid, whole += a[4 + j] * a[4 + j];
                        }
                        if (!tumbling && step == -2.18f) smallest = std::min(smallest, std::sqrt(height / whole));
                    }
                }
    check(ends, "a spinning wheel's picture at either end of the step is the frame's own");
    check(kept, "a spinning wheel between frames is the same wheel, turned part of the way");
    check(sized, "a spinning wheel keeps its size between frames");
    check(smallest < 0.5f, "blended entry by entry, the wheel would have shrunk to under half");
}
}  // namespace

// A HUD mark over a kart (gx::kContextFollowsWorld) moves part of the way between frames, in step
// with the kart; a plain HUD part, or a mark that moves a quarter of the screen in a tick, stays.
void world_marks() {
    const auto add_mark = [](gx::Frame& f, float x, uint8_t context) {
        gx::Load l{};
        l.tag = 0x80145741u;  // (a caller's address, bit 1 set as mtxtag.cpp gives it)
        l.view = 0;
        l.context = context;
        identity(l.mv);
        l.mv[3] = x;
        gx::State s{};
        std::memcpy(s.posmtx, l.mv, sizeof l.mv);
        s.projection[0][0] = 2.0f / 640, s.projection[0][3] = -1;
        s.projection[1][1] = 2.0f / 480, s.projection[1][3] = -1;
        s.projection[3][3] = 1;
        f.state_info.push_back(info(0, uint32_t(f.loads.size())));
        f.loads.push_back(l);
        f.states.push(s);
    };
    // (The test's view reaches 400 deep: a move past 3 of its units would be a model's jump.)
    for (const auto& [context, to, moves] : {std::tuple{gx::kContextFollowsWorld, 102.0f, true},
                                             std::tuple{gx::kContextNone, 102.0f, false},
                                             std::tuple{gx::kContextFollowsWorld, 420.0f, false}}) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        add_model(prev, 0, 0), add_model(cur, 0, 0.5f);
        add_mark(prev, 100, context), add_mark(cur, to, context);
        interp::Blender b;
        check(b.pair(prev, cur), "frames with a mark pair");
        std::vector<gx::State> out(cur.states.size());
        picture(b, cur, 0.5f, out);
        const float x = out[1].posmtx[0][3];
        check(moves ? std::fabs(x - 0.5f * (100 + to)) < 1e-4f : x == to,
              moves ? "a mark over the scene moves halfway between frames" : "a HUD part, or a mark that jumps, stays where the newer frame has it");
    }
}

// A veil laid over the whole view at its very edge, while something else moves: at every phase exactly the game's own
// matrix, whether the frame before had it or not. Put together again from camera and place, a last digit took it behind
// the edge, and some pictures between were without it (Wii Fit Plus's gym: black flashes).
void veil_at_the_edge() {
    const float turn = 0.7f, c = std::cos(turn), s = std::sin(turn);
    const float view[12] = {c, 0, s, 3.3f, 0, 1, 0, -1.7f, -s, 0, c, -11.3f};
    gx::Frame prev, cur;
    for (gx::Frame* f : {&prev, &cur}) {
        add_view(*f);
        std::memcpy(f->views[0].m, view, sizeof view);
        add_model(*f, 0, f == &cur ? 1.2f : 1.0f), add_model(*f, 0, 0);
        if (f == &cur) add_model(*f, 0, 0);  // (this one new)
        std::vector<gx::State> states;
        for (size_t i = 0; i < f->loads.size(); ++i) {
            states.push_back(f->states[i]);
            if (i == 0) continue;
            gx::Load& veil = f->loads[i];
            veil.tag = 0x80002000u + uint32_t(i) * 0x1000u;
            veil.mv[3] = 0.1f, veil.mv[7] = 0.3f, veil.mv[11] = -999.99f;
            std::memcpy(states[i].posmtx, veil.mv, sizeof veil.mv);
        }
        f->states.clear();
        for (const gx::State& state : states) f->states.push(state);
    }
    interp::Blender b;
    check(b.pair(prev, cur) && b.counts().paired == 2 && b.counts().alone == 1, "a veil over a scene that moves, and one that is new");
    bool stays = true, fresh = true, moves = true;
    std::vector<gx::State> out(cur.states.size());
    for (int k = 1; k < 64; ++k) {
        picture(b, cur, float(k) / 64.0f, out);
        moves &= out[0].posmtx[0][3] > 1.0f && out[0].posmtx[0][3] < 1.2f;
        stays &= std::memcmp(out[1].posmtx, cur.loads[1].mv, sizeof cur.loads[1].mv) == 0;
        fresh &= std::memcmp(out[2].posmtx, cur.loads[2].mv, sizeof cur.loads[2].mv) == 0;
    }
    check(moves, "what moves is between its two places");
    check(stays, "the veil stays exactly where the game has it in every picture between");
    check(fresh, "and so does the new one under a camera that stands still");
}

// Nothing moved since the frame before (a paused scene): no pictures between, the frame is shown
// again; one thing moving, or the camera, and they are drawn.
void still_frames() {
    const auto pair_of = [](float x0, float x1, float eye0, float eye1) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        prev.views[0].m[3] = -eye0, cur.views[0].m[3] = -eye1;
        add_model(prev, 0, 0), add_model(cur, 0, 0);
        add_model(prev, 0, x0), add_model(cur, 0, x1);
        interp::Blender b;
        const bool paired = b.pair(prev, cur);
        return std::pair<bool, bool>(paired, b.counts().still);
    };
    const auto still = pair_of(1, 1, 0, 0);
    check(!still.first && still.second, "still: a frame where nothing moved has no pictures between");
    const auto one = pair_of(1, 1.2f, 0, 0);
    check(one.first && !one.second, "still: one thing moving is blended");
    const auto camera = pair_of(1, 1, 0, 0.5f);
    check(camera.first && !camera.second, "still: the camera moving is blended");
}

// A cut the camera's place doesn't show: the field of view or the depth range jumping in a tick.
void projection_cuts() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 0.01f);
    interp::Blender b;
    check(b.pair(prev, cur) && b.counts().cuts == 0, "a camera standing still, its projection the same: blended");
    const gx::View still = cur.views[0];
    gx::View zoom = still, boost = still, deeper = still, wider = still;
    zoom.projection[0] *= 1.5f, zoom.projection[2] *= 1.5f;      // a third narrower
    wider.projection[0] /= 1.4f, wider.projection[2] /= 1.4f;    // two fifths wider
    boost.projection[0] *= 1.05f, boost.projection[2] *= 1.05f;  // a boost's few percent
    deeper.projection[5] *= 3.0f;                                // the far plane three times as far
    check(interp::projection_jump(still, zoom) && interp::projection_jump(still, wider), "a zoom cut either way is a cut");
    check(!interp::projection_jump(still, boost), "a camera's own few percent a tick is not");
    check(interp::projection_jump(still, deeper), "another area's far plane is a cut");
    gx::View none = zoom;
    none.has_projection = false;
    check(!interp::projection_jump(still, none), "without a projection nothing is said");
    cur.views[0] = zoom;
    check(!b.pair(prev, cur) && b.counts().cuts == 1, "paired across a zoom cut: the view isn't blended");
    cur.views[0] = boost;
    check(b.pair(prev, cur) && b.counts().cuts == 0, "and across a boost's widening, it is");
}

int main() {
    pal_frame_pacing();
    even_pictures();
    projection_cuts();
    still_frames();
    veil_at_the_edge();
    wheel_angle_starts_again();
    turning_texture();
    pose_maths();
    spinning_wheel();
    widened_interpolation();
    independent_views();
    split_hud_boundary();
    hud_copy_visibility();
    clipped_world_marker();
    countdown_overlay();
    texture_materials();
    shared_texture_matrices();
    recorded_shape();
    perspective_overlay();
    changed_texgen();
    invalid_view_transform();
    projection_signed_zero();
    jump_with_new_projection();
    skipped_frames();
    callback_handoff();
    world_marks();
    std::printf("interp_test: %d failures\n", failures);
    return failures ? 1 : 0;
}


