#include <array>
#include <cstdlib>
// The widened picture without the game (enhance.cpp, hud.cpp): the aspect
// getters and the cameras' rescaling over guest memory laid out as the game's
// (the offsets enhance.cpp names), and the HUD's placing on frames recorded
// through the real recorder from GX register writes, as mkdd_render_test
// makes them. No window, no GPU: the frames are inspected, not drawn.
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "build.hpp"
#include "builds.hpp"
#include "enhance.hpp"
#include "gx.hpp"
#include "hud.hpp"
#include "qilin/rt/system.hpp"
#include "race_readouts.hpp"
#include "recorder.hpp"
#include "sound_mix.hpp"
#include "texture.hpp"

namespace mkdd::mtxtag {
void note_wheels(bool) {}  // (mtxtag.cpp's, told of each frame's end)
}

namespace {

namespace rt = qilin::rt;
namespace gx = mkdd::gx;
namespace hud = mkdd::hud;
namespace enhance = mkdd::enhance;

int g_failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) ++g_failures, std::printf("FAILED: %s\n", what.c_str());
}
bool close(float a, float b, float tolerance = 0.02f) { return std::fabs(a - b) <= tolerance; }
uint32_t f2u(float f) { return std::bit_cast<uint32_t>(f); }
float peekf(uint32_t a) { return std::bit_cast<float>(rt::peek32(a)); }
void pokef(uint32_t a, float f) { rt::poke32(a, f2u(f)); }

// ---- The game's side ----

constexpr uint32_t kAspect = 0x803CBE08u, kAspectDiv2 = 0x803CBE0Cu, kRaceMgrPtr = 0x803CB7E8u, kKartCtrlPtr = 0x803CC588u,
                   kDisplayPtr = 0x803CBD70u;
constexpr uint32_t kRaceMgr = 0x80400000u, kRaceInfo = 0x80401000u, kKartCtrl = 0x80402000u, kCams = 0x80403000u, kDisplay = 0x80404000u;
constexpr float kWhole = 608.0f / 448.0f, kHalf = 608.0f / 223.0f;
uint32_t cam(unsigned i) { return kCams + 0x400 * i; }

float getter(uint32_t address) {
    for (const rt::Provided& p : enhance::replacements())
        if (p.address == address) {
            rt::Cpu c = rt::new_cpu();
            p.fn(c);
            check(c.ps0[1] == c.ps1[1], "a getter fills both halves of f1");
            return float(c.ps0[1]);
        }
    check(false, "no replacement at " + std::to_string(address));
    return 0;
}

// A frame: its drawing ends on the game's thread (endRender), then the GPU thread's recorder ends
// it, and must see the shape it was drawn with, whatever the game does meanwhile.
float frame() {
    const float drawn = enhance::frame_drawn();
    const bool race_on = enhance::in_race();
    const uint32_t manager = rt::peek32(kRaceMgrPtr);
    rt::poke32(kRaceMgrPtr, race_on ? 0 : kRaceMgr);  // the game moves on before the GPU thread gets there
    const float ended = enhance::end_frame();
    const bool ended_in_race = enhance::frame_in_race();
    rt::poke32(kRaceMgrPtr, manager);
    check(ended == drawn && ended_in_race == race_on, "the frame's end sees the shape its drawing ended with");
    return ended;
}

void race(int cameras, std::initializer_list<float> aspects) {
    rt::poke32(kRaceMgrPtr, kRaceMgr);
    rt::poke32(kRaceMgr + 0x38, kRaceInfo);
    rt::poke16(kRaceInfo + 0x20, uint16_t(cameras));
    rt::poke32(kKartCtrlPtr, kKartCtrl);
    unsigned i = 0;
    for (float a : aspects) rt::poke32(kKartCtrl + 0x200 + 4 * i, cam(i)), pokef(cam(i) + 0x168, a), ++i;
}

void test_draw_distance() {
    constexpr uint32_t far = 0x154u;
    race(2, {kWhole, kHalf});
    pokef(cam(0) + far, 10000.0f);
    pokef(cam(1) + far, 5000.0f);
    enhance::set_draw_distance(16);
    frame();
    frame();
    check(peekf(cam(0) + far) == 160000.0f && peekf(cam(1) + far) == 80000.0f,
          "draw distance scales both race cameras once");
    pokef(cam(1) + far, 4000.0f);
    frame();
    check(peekf(cam(1) + far) == 64000.0f, "game camera changes are scaled from their new original");
    enhance::set_draw_distance(1);
    frame();
    check(peekf(cam(0) + far) == 10000.0f && peekf(cam(1) + far) == 4000.0f,
          "original draw distance restores each camera's value");

    enhance::set_draw_distance(4);
    frame();
    rt::poke32(kKartCtrl + 0x200, cam(1));
    rt::poke32(kKartCtrl + 0x204, cam(0));
    frame();
    check(peekf(cam(0) + far) == 40000.0f && peekf(cam(1) + far) == 16000.0f,
          "changing viewport slots keeps each camera's original draw distance");
    rt::poke32(kRaceMgrPtr, 0);
    frame();

    race(2, {kWhole, kHalf});
    pokef(cam(0) + far, 10000.0f);
    pokef(cam(1) + far, 5000.0f);
    frame();
    rt::poke16(kRaceInfo + 0x20, 1);
    frame();
    enhance::set_draw_distance(1);
    frame();
    check(peekf(cam(0) + far) == 10000.0f && peekf(cam(1) + far) == 20000.0f,
          "restoring draw distance only writes to the active cameras");
    rt::poke16(kRaceInfo + 0x20, 2);
    frame();
    check(peekf(cam(1) + far) == 5000.0f, "a camera returning to the active views restores its original draw distance");
    rt::poke32(kRaceMgrPtr, 0);
}

void test_game_side() {
    pokef(kAspect, kWhole), pokef(kAspectDiv2, kHalf);  // as __sinit_systemData_cpp leaves them
    rt::poke32(kRaceMgrPtr, 0);
    check(enhance::replacements().size() == 3, "three getters are replaced");
    check(getter(0x801D0F50u) == kWhole && getter(0x801D0F58u) == kHalf && getter(0x801D0F60u) == kWhole,
          "before anything is asked for the getters give the game's own values");
    check(close(enhance::shown_aspect(), 4.0f / 3.0f, 1e-6f), "and the picture is 4:3");

    // 16:9 asked for outside a race: taken up at the frame's end, shown 4:3.
    enhance::set_aspect(16.0f / 9.0f, mkdd::Hud::edges);
    check(getter(0x801D0F50u) == kWhole, "a change waits for the end of the frame");
    check(frame() == 1.0f, "outside a race a frame isn't widened");
    const float w169 = (16.0f / 9.0f) / (4.0f / 3.0f);
    check(enhance::widening() == w169, "16:9 is 4/3 as wide");
    check(getter(0x801D0F50u) == kWhole * w169 && getter(0x801D0F60u) == kWhole * w169, "the whole screen's and a quarter's aspect widen");
    check(getter(0x801D0F58u) == kHalf * w169, "half the screen's aspect widens");
    check(close(enhance::shown_aspect(), 4.0f / 3.0f, 1e-6f), "menus stay 4:3 at 16:9");
    check(!enhance::in_race(), "no race without RaceMgr");

    // A race starts: DoPort copies the getters' values; frames are shown wide.
    race(4, {kWhole * w169, kWhole * w169, kHalf * w169, kHalf * w169});
    check(enhance::in_race(), "a race with RaceMgr");
    check(frame() == w169, "a race's frame is widened");
    check(close(enhance::shown_aspect(), 16.0f / 9.0f, 1e-6f), "and shown 16:9");
    check(peekf(cam(0) + 0x168) == kWhole * w169, "cameras are left alone while nothing changes");

    // 21:9 during the race: this frame was drawn at 16:9, the cameras change for the next.
    enhance::set_aspect(64.0f / 27.0f, mkdd::Hud::middle);
    const float w219 = (64.0f / 27.0f) / (4.0f / 3.0f);
    check(frame() == w169, "the frame a change arrives in keeps its own shape");
    check(close(peekf(cam(0) + 0x168), kWhole * w219, 1e-5f) && close(peekf(cam(1) + 0x168), kWhole * w219, 1e-5f),
          "live cameras are rescaled (whole screen)");
    check(close(peekf(cam(2) + 0x168), kHalf * w219, 1e-5f) && close(peekf(cam(3) + 0x168), kHalf * w219, 1e-5f),
          "live cameras are rescaled (halves)");
    check(frame() == w219 && close(enhance::shown_aspect(), 64.0f / 27.0f, 1e-6f), "the next frame is 21:9");

    // A change of shape with something else where a camera should be: that one is left, the others follow, the game goes on.
    {
        pokef(cam(1) + 0x168, 400.0f);
        enhance::set_aspect(16.0f / 9.0f, mkdd::Hud::edges), frame();
        check(peekf(cam(1) + 0x168) == 400.0f && close(peekf(cam(0) + 0x168), kWhole * w169, 1e-5f), "what is no camera is left alone as the shape changes");
        const uint32_t ctrl = rt::peek32(kKartCtrlPtr);
        rt::poke32(kKartCtrlPtr, 0);
        enhance::set_aspect(4.0f / 3.0f, mkdd::Hud::edges), frame();
        check(enhance::widening() == 1.0f, "with no cameras to be found the new shape waits for the next race");
        rt::poke32(kKartCtrlPtr, ctrl);
        enhance::set_aspect(64.0f / 27.0f, mkdd::Hud::middle), frame();
    }

    // Two cameras: the others' slots aren't touched.
    race(2, {kHalf * w219, kHalf * w219});
    pokef(cam(2) + 0x168, 123.0f);
    enhance::set_aspect(32.0f / 9.0f, mkdd::Hud::edges);
    frame();
    const float w329 = (32.0f / 9.0f) / (4.0f / 3.0f);
    check(close(peekf(cam(0) + 0x168), kHalf * w329, 1e-5f) && close(peekf(cam(1) + 0x168), kHalf * w329, 1e-5f), "two cameras rescaled to 32:9");
    check(peekf(cam(2) + 0x168) == 123.0f, "a camera past the count is left alone");

    // Back to 4:3 and the cameras hold the game's own values again.
    enhance::set_aspect(4.0f / 3.0f, mkdd::Hud::edges);
    frame();
    check(close(peekf(cam(0) + 0x168), kHalf, 1e-5f) && enhance::widening() == 1.0f, "4:3 gives the cameras their own aspect back");
    check(getter(0x801D0F58u) == kHalf, "and the getters theirs, exactly");

    // The race ends (KartCtrl's pointer stays, stale): nothing of it is read.
    enhance::set_aspect(16.0f / 9.0f, mkdd::Hud::edges);
    frame();
    rt::poke32(kRaceMgrPtr, 0);
    rt::poke32(kKartCtrlPtr, 0x12345678u);
    enhance::set_aspect(64.0f / 27.0f, mkdd::Hud::edges);
    check(frame() == 1.0f && enhance::widening() == w219, "outside a race a change touches no camera");
    check(close(enhance::shown_aspect(), 4.0f / 3.0f, 1e-6f), "and the picture is 4:3 again");

    // The limits: never narrower than 4:3, never past 4:1.
    enhance::set_aspect(1.0f, mkdd::Hud::edges), frame();
    check(enhance::widening() == 1.0f, "narrower than 4:3 is 4:3");
    enhance::set_aspect(8.0f, mkdd::Hud::edges), frame();
    check(enhance::widening() == 3.0f, "wider than 4:1 is 4:1");
    enhance::set_aspect(4.0f / 3.0f, mkdd::Hud::edges), frame();

    // LAN's draw skip.
    rt::poke32(kDisplayPtr, 0);
    enhance::draw_every_tick();  // (no display yet: nothing to do)
    rt::poke32(kDisplayPtr, kDisplay);
    rt::poke32(kDisplay + 0x38, 2), enhance::draw_every_tick();
    check(rt::peek32(kDisplay + 0x38) == 1, "a draw interval of 2 becomes 1");
    enhance::draw_every_tick();
    check(rt::peek32(kDisplay + 0x38) == 1, "and 1 stays");
    // A build whose display isn't where the description has it (verify_build's left_out): left alone.
    // (The places are looked up once a thread.)
    rt::poke32(kDisplay + 0x38, 2);
    mkdd::build::left_out().push_back("mspDisplay__6System");
    std::thread(enhance::draw_every_tick).join();
    check(rt::peek32(kDisplay + 0x38) == 2, "an unknown display is left alone");
    mkdd::build::left_out().clear();
}

// ---- The HUD, through the recorder ----

// GX's registers as gpu.cpp keeps them, set up as J2D draws: a viewport and a
// scissor box in the 608x448 frame, an orthographic projection over a box of
// the game's 2D coordinates, coloured quads through position matrix 0 (identity).
struct Gx {
    uint32_t cp[256] = {}, xf[0x1058] = {}, bp[256] = {};
    Gx() { bp[0x53] = 0x595000, bp[0x54] = 0x15; }
    gx::Registers regs() const { return {cp, xf, bp}; }
    void BP(uint32_t reg, uint32_t v) { bp[reg] = v, gx::bp_written(reg, v, true); }
    void XF(uint32_t a, uint32_t v) { xf[a] = v, gx::state_changed(); }
    void XFf(uint32_t a, float v) { XF(a, f2u(v)); }
    void CP(uint32_t reg, uint32_t v) { cp[reg] = v, gx::state_changed(); }

    void setup() {
        BP(0x00, 1u << 4);
        BP(0x59, (342u >> 1) | ((342u >> 1) << 10));
        for (uint32_t row = 0; row < 3; ++row) XFf(row * 4 + row, 1.0f);
        CP(0x30, 30u << 6);
        XF(0x1009, 1), XF(0x100E, 1), XF(0x1010, 1), XF(0x103F, 0);
        BP(0x28, 0);
        BP(0xC0, 10u | (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19));
        BP(0xC1, (5u << 4) | (7u << 7) | (7u << 10) | (7u << 13) | (1u << 19));
        for (uint32_t s = 0; s < 4; ++s) BP(0xF6 + 2 * s, 0 | (1u << 2)), BP(0xF7 + 2 * s, 2 | (3u << 2));
        BP(0xF3, (7u << 16) | (7u << 19));
        BP(0x40, 1u | (3u << 1) | (1u << 4));
        BP(0x41, 1u << 3);
        BP(0x43, 0);
        CP(0x50, (1u << 9) | (1u << 13));  // position and colour, direct
        CP(0x60, 0);
        CP(0x70, 1u | (4u << 1) | (5u << 14));  // xyz f32, RGBA8
        view(0, 0, 608, 448);
        scissor(0, 0, 608, 448);
        ortho(0, 608, 0, 448);
    }
    void view(float x, float y, float w, float h) {
        XFf(0x101A, w / 2), XFf(0x101B, -h / 2), XFf(0x101C, 16777215.0f);
        XFf(0x101D, 342.0f + x + w / 2), XFf(0x101E, 342.0f + y + h / 2), XFf(0x101F, 16777215.0f);
    }
    void scissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        BP(0x20, (342u + y) | ((342u + x) << 12));
        BP(0x21, (342u + y + h - 1) | ((342u + x + w - 1) << 12));
    }
    void ortho(float l, float r, float t, float b) {  // C_MTXOrtho, near 0, far 1
        XFf(0x1020, 2 / (r - l)), XFf(0x1021, -(r + l) / (r - l)), XFf(0x1022, 2 / (t - b)), XFf(0x1023, -(t + b) / (t - b));
        XFf(0x1024, -1.0f), XFf(0x1025, -1.0f), XF(0x1026, 1);
    }
    void perspective() { XFf(0x1020, 1.0f), XFf(0x1021, 0.0f), XFf(0x1022, 1.3f), XFf(0x1023, 0.0f), XF(0x1026, 0); }
    // A quad; `own_draw`: as a pane with its own matrix load (else it joins the draw before it).
    void quad(float x0, float y0, float x1, float y1, bool own_draw = true, float z = 0) {
        if (own_draw) gx::state_changed();
        std::vector<uint8_t> data;
        const float v[4][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
        for (const auto& p : v) {
            for (float c : {p[0], p[1], z})
                for (int i = 3; i >= 0; --i) data.push_back(uint8_t(f2u(c) >> (8 * i)));
            data.insert(data.end(), {255, 255, 255, 255});
        }
        gx::record_primitive(regs(), 0x80, data.data(), 4);
    }
    // An EFB copy to a texture, as an effect capturing its work area.
    void copy_texture(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        BP(0x49, x | (y << 10)), BP(0x4A, (w - 1) | ((h - 1) << 10)), BP(0x4B, 0x00400000u >> 5);
        const uint32_t cmd = 3u << 3;
        BP(0x52, cmd);
        gx::record_copy(regs(), cmd);
    }
    // The copy to the XFB that ends the frame; the frame as the renderer would get it.
    std::unique_ptr<gx::Frame> end(uint32_t lines = 448, uint32_t step = 256) {
        BP(0x49, 0), BP(0x4A, 607u | ((lines - 1) << 10)), BP(0x4B, 0x00500000u >> 5), BP(0x4D, 608 / 16), BP(0x4E, step);
        const uint32_t cmd = 1u << 14 | (step != 256 ? 1u << 10 : 0);
        BP(0x52, cmd);
        gx::record_copy(regs(), cmd);
        std::unique_ptr<gx::Frame> f = gx::next_frame(0), more;
        while ((more = gx::next_frame(0))) f = std::move(more);
        return f;
    }
};

// Where draw `i` of a frame lands across the EFB, in pixels (the test's quads go
// through the identity matrix, so the projection's first row and the viewport say).
struct Span {
    float x0 = 1e30f, x1 = -1e30f;
};
Span span_of(const gx::Frame& f, size_t i) {
    Span s;
    const gx::Draw& d = f.draws[i];
    const gx::State st = f.states[d.state];  // (a copy: the frame keeps its states as blocks)
    const float* row = st.projection[0];
    const auto one = [&](const float* pos) {
        const float px = d.viewport[0] + (row[0] * pos[0] + row[3] + 1) * 0.5f * d.viewport[2];
        s.x0 = std::min(s.x0, px), s.x1 = std::max(s.x1, px);
    };
    for (uint32_t k = 0; k < d.index_count; ++k) {
        const uint32_t v = d.direct ? d.first_index + k : f.indices[d.first_index + k];
        one(d.pipeline.small_vertices == gx::kLayoutTiny ? f.tiny[v].pos : d.pipeline.small_vertices ? f.small[v].pos : f.vertices[v].pos);
    }
    return s;
}

float g_test_widening = 1.0f;

// One scene recorded twice, unwidened and widened: draw `i` must have gone from
// its own span to that span squeezed about `anchor` (NaN: left exactly as it was).
struct Expect {
    size_t draw;
    float anchor;
    const char* what;
    bool clipped = false;  // its scissor is a pane's clip: squeezed about the same anchor
};
template <class Scene>
void scene(const char* name, hud::Place place, float aspect, Scene&& draw, std::initializer_list<Expect> expects, size_t draws) {
    const float w = aspect / (4.0f / 3.0f);
    hud::set_place(place);
    Gx g;
    g_test_widening = 1.0f;
    g.setup(), draw(g);
    auto plain = g.end();
    g_test_widening = w;
    g.setup(), draw(g);
    auto wide = g.end();
    const std::string at = std::string(name) + " at " + std::to_string(aspect).substr(0, 4) + ": ";
    if (!plain || !wide || plain->draws.size() != draws || wide->draws.size() != draws) {
        check(false, at + "the scene records " + std::to_string(draws) + " draws (got " + std::to_string(wide ? wide->draws.size() : 0) + ")");
        return;
    }
    for (const Expect& e : expects) {
        const Span o = span_of(*plain, e.draw), n = span_of(*wide, e.draw);
        if (std::isnan(e.anchor)) {
            check(n.x0 == o.x0 && n.x1 == o.x1 && wide->draws[e.draw].state == plain->draws[e.draw].state,
                  at + e.what + " is left as drawn (" + std::to_string(n.x0) + ".." + std::to_string(n.x1) + ")");
            continue;
        }
        const float x0 = e.anchor + (o.x0 - e.anchor) / w, x1 = e.anchor + (o.x1 - e.anchor) / w;
        check(close(n.x0, x0) && close(n.x1, x1),
              at + e.what + ": " + std::to_string(o.x0) + ".." + std::to_string(o.x1) + " about " + std::to_string(e.anchor) + " should be " +
                  std::to_string(x0) + ".." + std::to_string(x1) + ", is " + std::to_string(n.x0) + ".." + std::to_string(n.x1));
        // What the squeeze is for: shown `w` times as wide, the part has the width it had at 4:3.
        check(close((n.x1 - n.x0) * w, o.x1 - o.x0, 0.05f), at + e.what + " keeps its 4:3 width on screen");
        const int32_t* os = plain->draws[e.draw].scissor;
        const int32_t* ns = wide->draws[e.draw].scissor;
        if (e.clipped) {
            const float s0 = e.anchor + (float(os[0]) - e.anchor) / w, s1 = e.anchor + (float(os[0] + os[2]) - e.anchor) / w;
            check(std::abs(float(ns[0]) - s0) <= 0.51f && std::abs(float(ns[0] + ns[2]) - s1) <= 0.51f && ns[1] == os[1] && ns[3] == os[3],
                  at + e.what + "'s clip goes with it: " + std::to_string(ns[0]) + "+" + std::to_string(ns[2]) + ", about " + std::to_string(s0) + ".." +
                      std::to_string(s1));
        } else {
            check(std::equal(os, os + 4, ns), at + e.what + "'s scissor (a view) is left as it was");
        }
    }
    gx::recycle_frame(std::move(plain));
    gx::recycle_frame(std::move(wide));
}

constexpr float kLeave = std::numeric_limits<float>::quiet_NaN();

void test_hud() {
    hud::set_widening_source([] { return g_test_widening; });
    hud::set_follows_world(nullptr);
    for (const float aspect : {16.0f / 9.0f, 64.0f / 27.0f, 32.0f / 9.0f}) {
        // One view, the whole screen.
        const auto one_view = [](Gx& g) {
            g.quad(20, 20, 120, 60);      // 0: top left
            g.quad(488, 20, 588, 60);     // 1: top right
            g.quad(254, 200, 354, 240);   // 2: the middle
            g.quad(0, 0, 608, 448);       // 3: a fade
            g.quad(14, 300, 594, 330);    // 4: a bar 95% of the width
            g.quad(150, 100, 200, 120);   // 5, 6: two pieces of a line; the first alone would go left,
            g.quad(202, 100, 262, 120);   //       together their centre (206) is in the middle third
            g.quad(150, 400, 200, 420);   // 7: the same piece on a line of its own
            g.quad(20, 150, 60, 170);     // 8: two quads in one draw (a text line's glyphs)
            g.quad(70, 150, 110, 170, false);
            g.perspective();
            g.quad(-0.2f, -0.2f, 0.2f, 0.2f, true, -1);  // 9: 3D
        };
        scene("one view, edges", hud::Place::edges, aspect, one_view,
              {{0, 0, "a part at the left"}, {1, 608, "a part at the right"}, {2, 304, "a part in the middle third"},
               {3, kLeave, "a full-screen fade"}, {4, kLeave, "a bar across the screen"},
               {5, 206, "the first piece of a line"}, {6, 206, "the second piece of a line"}, {7, 0, "a piece on its own line"},
               {8, 0, "a draw of two quads"}, {9, kLeave, "a 3D draw"}},
              10);
        scene("one view, middle", hud::Place::middle, aspect, one_view,
              {{0, 304, "a part at the left"}, {1, 304, "a part at the right"}, {2, 304, "a part in the middle"},
               {3, kLeave, "a full-screen fade"}, {5, 304, "a piece of a line"}, {8, 304, "a draw of two quads"}, {9, kLeave, "a 3D draw"}},
              10);
        scene("one view, stretched", hud::Place::stretched, aspect, one_view,
              {{0, kLeave, "a part at the left"}, {1, kLeave, "a part at the right"}, {2, kLeave, "a part in the middle"}, {5, kLeave, "a line"}},
              10);

        // The squares a race appears from: one effect over the whole screen, with a part of the HUD under it.
        const auto squares = [](Gx& g) {
            g.quad(20, 20, 120, 60);  // 0: top left
            for (int row = 0; row < 8; ++row)
                for (int column = row & 1; column < 11; column += 2)
                    g.quad(float(column) * 56, float(row) * 56, float(column + 1) * 56, float(row + 1) * 56);  // 1-44
        };
        scene("a wipe of squares", hud::Place::edges, aspect, squares,
              {{0, 0, "a part beside them"}, {1, kLeave, "the first square"}, {3, kLeave, "one at the left"}, {4, kLeave, "one in the middle"}, {44, kLeave, "the last"}}, 45);
        const auto stripes = [](Gx& g) {
            g.quad(20, 20, 120, 60);  // 0
            g.quad(0, 0, 40, 448), g.quad(76, 0, 106, 448), g.quad(540, 0, 560, 448);  // 1-3
        };
        scene("a wipe of stripes", hud::Place::edges, aspect, stripes, {{0, 0, "a part beside them"}, {1, kLeave, "the first"}, {3, kLeave, "the last"}}, 4);
        // Two views, one above the other, each the screen's width (the game's
        // sca3DViewPortDiv2): the 2D box is still the whole screen, cut by a scissor.
        const auto two_views = [](Gx& g) {
            g.scissor(0, 0, 608, 223);
            g.quad(20, 20, 120, 60);     // 0
            g.quad(500, 180, 590, 210);  // 1
            g.scissor(0, 225, 608, 223);
            g.quad(20, 245, 120, 285);   // 2
            g.quad(500, 400, 590, 430);  // 3
            g.quad(0, 225, 608, 448);    // 4: the lower view's fade
        };
        scene("two views, edges", hud::Place::edges, aspect, two_views,
              {{0, 0, "the upper view's left part"}, {1, 608, "the upper view's right part"}, {2, 0, "the lower view's left part"},
               {3, 608, "the lower view's right part"}, {4, kLeave, "a view's fade"}},
              5);
        scene("two views, middle", hud::Place::middle, aspect, two_views, {{0, 304, "the upper view's left part"}, {3, 304, "the lower view's right part"}}, 5);

        // Four views by scissor boxes in the whole screen's 2D box.
        const auto four_scissors = [](Gx& g) {
            g.scissor(0, 0, 303, 223);
            g.quad(10, 10, 60, 40);        // 0: top-left view, its left
            g.quad(240, 10, 290, 40);      // 1: top-left view, its right (by the divider)
            g.quad(126, 100, 176, 130);    // 2: top-left view, its middle
            g.scissor(305, 225, 303, 223);
            g.quad(320, 240, 380, 270);    // 3: bottom-right view, its left (by the divider)
            g.quad(540, 240, 600, 270);    // 4: bottom-right view, its right
            g.quad(305, 225, 608, 448);    // 5: that view's fade
            g.scissor(240, 100, 50, 30);   // 6: a pane in the first quarter, clipped to its own box
            g.quad(238, 98, 292, 132);
        };
        scene("four views by scissor, edges", hud::Place::edges, aspect, four_scissors,
              {{0, 0, "a quarter's left part"}, {1, 303, "a quarter's right part"}, {2, 151, "a quarter's middle part"},
               {3, 305, "the last quarter's left part"}, {4, 608, "the last quarter's right part"}, {5, kLeave, "a quarter's fade"},
               {6, 303, "a clipped pane at a quarter's right", true}},
              7);
        scene("four views by scissor, middle", hud::Place::middle, aspect, four_scissors,
              {{0, 151.5f, "a quarter's left part"}, {1, 151.5f, "a quarter's right part"}, {3, 456.5f, "the last quarter's left part"},
               {4, 456.5f, "the last quarter's right part"}, {6, 151.5f, "a clipped pane", true}},
              7);

        // J2D panes clipped to their own boxes (J2DPane::draw): the item window's frame, and the item
        // filling its slot's scissor. The item is no view of its own: it goes with the frame.
        const auto item_window = [](Gx& g) {
            g.quad(60, 20, 200, 80);       // 0: the window's frame (full-screen scissor)
            g.scissor(70, 28, 60, 44);     // 1: the item, its slot's box as the scissor
            g.quad(70, 28, 130, 72);
            g.scissor(140, 28, 50, 44);    // 2: the second slot's item, larger than its box
            g.quad(130, 20, 200, 80);
            g.scissor(400, 20, 160, 60);   // 3: a pane at the right, clipped
            g.quad(400, 20, 560, 80);
            g.scissor(0, 300, 608, 40);    // 4: a banner pane across the screen
            g.quad(0, 300, 608, 340);
            g.scissor(520, 400, 40, 30);   // 5: a pane wholly outside its clip: nothing of it shows
            g.quad(300, 200, 340, 230);
            g.scissor(0, 0, 608, 448);
        };
        scene("the item window, edges", hud::Place::edges, aspect, item_window,
              {{0, 0, "the item window's frame"}, {1, 0, "the item in its slot", true}, {2, 0, "an item larger than its slot", true},
               {3, 608, "a clipped pane at the right", true}, {4, kLeave, "a banner pane across the screen"},
               {5, kLeave, "a pane outside its clip"}},
              6);
        scene("the item window, middle", hud::Place::middle, aspect, item_window,
              {{0, 304, "the item window's frame"}, {1, 304, "the item in its slot", true}}, 6);

        // The end-of-race menu, as a captured frame of it draws it (a time trial's, the cursor on its
        // first line): each star at the outer end of its trail, three thin lines from the middle.
        // The stars go with the menu (alone they went to the edges, far from the text); a thin line
        // that stops short of the middle carries nothing.
        const auto race_menu = [](Gx& g) {
            for (const float y : {151.0f, 139.0f, 145.0f}) g.quad(120, y, 304, y + 4);  // 0-2: the left star's trail
            for (const float y : {151.0f, 139.0f, 145.0f}) g.quad(304, y, 488, y + 4);  // 3-5: the right star's
            g.quad(175.7f, 128.8f, 434.3f, 161.2f);  // 6: "RETRY", the cursor's line
            g.quad(77.3f, 121.3f, 122.7f, 166.7f);   // 7: the left star
            g.quad(485.3f, 121.3f, 530.7f, 166.7f);  // 8: the right star
            g.quad(177, 161, 433, 193);              // 9: "CHANGE COURSE"
            g.quad(20, 400, 120, 440);               // 10: a part at the left, with a thin line
            g.quad(110, 418, 250, 422);              // 11: to it that doesn't reach the middle
        };
        scene("the end-of-race menu, edges", hud::Place::edges, aspect, race_menu,
              {{0, 304, "the left star's trail"}, {3, 304, "the right star's trail"}, {6, 304, "the cursor's line"},
               {7, 304, "the left star"}, {8, 304, "the right star"}, {9, 304, "the next line, which the stars reach down to"},
               {10, 0, "a part with a line short of the middle"}, {11, 0, "that line"}},
              12);

        // The same menu while the cursor goes from its first line to the second, as the game moves it
        // (Pause2D): the stars travel for 8 frames, their size pulsing between 36 and 47 pixels, while
        // the first line's trails shrink and the second's grow: no trail reaches a star. The stars stay
        // with the text all the way; a map the right star lies on stays at its edge.
        for (int step = 0; step <= 8; ++step) {
            const float star = 36.0f * (1.0f + 0.3f * float(step) / 8), y = 143.0f + 40.0f * float(step) / 8;
            const float shrinking = 184.0f * float(std::max(0, 7 - step)) / 7, growing = 184.0f * float(std::min(7, step)) / 7;
            const auto moving = [&](Gx& g) {
                g.quad(102 - star / 2, y - star / 2, 102 + star / 2, y + star / 2);  // 0, 1: the stars
                g.quad(509 - star / 2, y - star / 2, 509 + star / 2, y + star / 2);
                g.quad(177, 129, 433, 161);  // 2, 3: the two lines' text
                g.quad(177, 169, 433, 201);
                g.quad(480, 100, 590, 300);  // 4: the map
                for (const auto& [line, length] : {std::pair{145.0f, shrinking}, {185.0f, growing}})
                    if (length > 0) g.quad(304 - length, line, 304, line + 4), g.quad(304, line, 304 + length, line + 4);
            };
            const bool one_line = step == 0 || step >= 7;
            // A line of text is squeezed about the stars' middle while they are beside it, else about its trails'.
            const auto middle = [&](float top, float trail) { return y + star / 2 > top && y - star / 2 < top + 32 ? 305.5f : trail > 127 ? 304.0f : 305.0f; };
            scene(("the menu's cursor on its way, step " + std::to_string(step)).c_str(), hud::Place::edges, aspect, moving,
                  {{0, 305.5f, "the left star"}, {1, 305.5f, "the right star"}, {2, middle(129, shrinking), "the first line's text"},
                   {3, middle(169, growing), "the second line's text"}, {4, 608, "the map under the right star"}},
                  one_line ? 7 : 9);
        }
        // Two alike at the sides with nothing between them, or with a part that isn't midway, keep their edges.
        scene("two alike at the sides", hud::Place::edges, aspect,
              [](Gx& g) {
                  g.quad(20, 20, 60, 60), g.quad(548, 20, 588, 60);      // 0, 1: nothing between
                  g.quad(20, 200, 60, 240), g.quad(548, 200, 588, 240);  // 2, 3:
                  g.quad(150, 200, 330, 240);                            // 4: not midway
                  g.quad(20, 300, 60, 340), g.quad(548, 300, 588, 340);  // 5, 6:
                  g.quad(280, 300, 328, 340);                            // 7: midway, but no menu's line
              },
              {{0, 0, "the left one"}, {1, 608, "the right one"}, {2, 0, "the left one by a part"}, {3, 608, "the right one by a part"},
               {5, 0, "the left one by a small part"}, {6, 608, "the right one by a small part"}},
              8);

        // Four views by viewports, each with a 2D box of its own (608 wide, mapped to 303 pixels).
        const auto four_viewports = [](Gx& g) {
            g.view(305, 0, 303, 223), g.scissor(305, 0, 303, 223);
            g.quad(20, 20, 120, 60);     // 0: at pixels 315..365
            g.quad(488, 20, 588, 60);    // 1: at pixels 548..598
            g.quad(0, 0, 608, 448);      // 2
        };
        scene("four views by viewport, edges", hud::Place::edges, aspect, four_viewports,
              {{0, 305, "a quarter's left part"}, {1, 608, "a quarter's right part"}, {2, kLeave, "a quarter's fade"}}, 3);
        scene("four views by viewport, middle", hud::Place::middle, aspect, four_viewports,
              {{0, 456.5f, "a quarter's left part"}, {1, 456.5f, "a quarter's right part"}}, 3);

        // An effect's work area: flat draws a texture copy then reads are no HUD.
        scene("a captured area", hud::Place::edges, aspect,
              [](Gx& g) {
                  g.quad(20, 20, 100, 60);  // 0: inside what's copied
                  g.copy_texture(0, 0, 128, 128);
                  g.quad(20, 300, 100, 340);  // 1: drawn after, elsewhere
                  g.quad(20, 20, 100, 60);    // 2: drawn after the copy, in the same place
              },
              {{0, kLeave, "a draw a copy reads back"}, {1, 0, "a part drawn after the copy"}, {2, 0, "a part drawn over the copied area later"}}, 3);

        // A mark that follows a kart keeps its place and loses only the stretch.
        hud::set_follows_world([](const gx::Frame&, const gx::Draw& d) { return d.primitive == 777; });
        scene("a mark over a kart", hud::Place::edges, aspect,
              [](Gx& g) {
                  gx::set_primitive_serial(777);
                  g.quad(40, 100, 80, 120);  // 0: in the left third
                  gx::set_primitive_serial(0);
                  g.quad(40, 300, 80, 320);  // 1: an ordinary part beside it
              },
              {{0, 60, "a mark at the left"}, {1, 0, "a part at the left"}}, 2);
        scene("a mark over a kart, middle", hud::Place::middle, aspect,
              [](Gx& g) {
                  gx::set_primitive_serial(777);
                  g.quad(40, 100, 80, 120);
                  gx::set_primitive_serial(0);
              },
              {{0, 60, "a mark at the left"}}, 1);
        hud::set_follows_world(nullptr);
    }
    // At 4:3 nothing is touched at all.
    scene("4:3", hud::Place::edges, 4.0f / 3.0f, [](Gx& g) { g.quad(20, 20, 120, 60); }, {{0, kLeave, "a part"}}, 1);

    // The rule on its own.
    float a = 0;
    check(hud::anchor_of(hud::Place::edges, 0, 608, 100, 200, false, a) && a == 0, "centre 150 of 608: the left edge");
    check(hud::anchor_of(hud::Place::edges, 0, 608, 180, 240, false, a) && a == 210, "centre 210: its own centre");
    check(hud::anchor_of(hud::Place::edges, 0, 608, 400, 500, false, a) && a == 608, "centre 450: the right edge");
    check(hud::anchor_of(hud::Place::edges, 0, 608, 80, 306, false, a) && a == 304, "centre 193 but reaching the middle (the countdown's speed lines): the middle");
    check(hud::anchor_of(hud::Place::edges, 0, 608, 302, 528, false, a) && a == 304, "... and from the right");
    check(!hud::anchor_of(hud::Place::edges, 0, 608, 30, 578, false, a), "548 of 608 wide (90%) fills the view");
    check(hud::anchor_of(hud::Place::edges, 0, 608, 31, 577, false, a), "546 of 608 doesn't");
    check(!hud::anchor_of(hud::Place::edges, 0, 608, -200, 800, false, a), "wider than the view fills it");
    check(!hud::anchor_of(hud::Place::stretched, 0, 608, 100, 200, false, a), "stretched: nothing is placed");
}

// Where draw `i` lands down the EFB, in pixels (as hud.cpp finds a flat draw's extent).
Span span_down(const gx::Frame& f, size_t i) {
    Span s;
    const gx::Draw& d = f.draws[i];
    const gx::State st = f.states[d.state];
    const float* row = st.projection[1];
    const float flip = st.pixel_center[1] < 0 ? 1.0f : -1.0f;
    for (uint32_t k = 0; k < d.index_count; ++k) {
        const uint32_t v = d.direct ? d.first_index + k : f.indices[d.first_index + k];
        const float* pos = d.pipeline.small_vertices == gx::kLayoutTiny ? f.tiny[v].pos : d.pipeline.small_vertices ? f.small[v].pos : f.vertices[v].pos;
        const float py = d.viewport[1] + (1 - flip * (row[1] * pos[1] + row[3])) * 0.5f * d.viewport[3];
        s.x0 = std::min(s.x0, py), s.x1 = std::max(s.x1, py);
    }
    return s;
}

// A race's readouts: each view's own kart's speed, and the places of several views.
void test_race_readouts() {
    namespace readouts = mkdd::readouts;
    race(2, {kHalf, kHalf});
    constexpr uint32_t kBody = 0x80320000u;
    rt::poke8(cam(0) + 0xE3, 0), rt::poke8(cam(1) + 0xE3, 1);
    for (unsigned k = 0; k < 2; ++k) rt::poke32(kKartCtrl + 0xA0 + 4 * k, kBody + 0x1000 * k), rt::poke32(kBody + 0x1000 * k + 0x578, 0);
    pokef(kBody + 0x444, 50.0f), pokef(kBody + 0x1444, -20.0f);
    (void)frame();
    check(readouts::g_views == 2 && close(readouts::g_kmh[0], 54.0f, 0.01f) && close(readouts::g_kmh[1], 21.6f, 0.01f), "each view has its own kart's speed, backwards too");
    rt::poke32(kBody + 0x578, 0x200), rt::poke32(kKartCtrl + 0xA4, 0);
    (void)frame();
    check(readouts::g_kmh[0] == 0.0f && readouts::g_kmh[1] < 0, "a kart held still stands, and one that isn't there has no speed");
    rt::poke32(kRaceMgrPtr, 0);
    (void)frame();
    check(readouts::g_views == 0, "outside a race there is none");
    check(readouts::shown_speed(100.0f, false) == 100 && readouts::shown_speed(100.0f, true) == 70, "in km/h or mph, as the game counts them");
    const readouts::Area wide = readouts::picture(1920, 1080, 4.0f / 3.0f), tall = readouts::picture(1000, 1000, 2.0f);
    check(wide.x == 240 && wide.w == 1440 && wide.h == 1080 && tall.y == 250 && tall.h == 500, "over the picture, not the bars beside it");
    const readouts::Area low = readouts::view(wide, 2, 1), fourth = readouts::view(wide, 4, 3);
    check(low.y == 540 && low.w == 1440 && fourth.x == 960 && fourth.y == 540 && fourth.w == 720, "two views are one above the other, four in the corners");
    const mkdd::GcPad p{true, 0x0300, -100, 37, 0, 0, 200, 9}, back = readouts::unpacked(readouts::packed(p));
    check(back.connected && back.buttons == 0x0300 && back.stick_x == -100 && back.stick_y == 37 && back.l == 200 && back.r == 9, "what is pressed comes over whole");
}

// The race cameras' angle: where it is read it is the player's, and where the game keeps it its own.
void test_camera_view() {
    check(close(enhance::seen_angle(60.0f, 1.0f), 60.0f, 0.001f) && close(enhance::seen_angle(60.0f, 1.5f), 81.787f, 0.01f) && enhance::seen_angle(115.0f, 2.0f) <= 130.0f,
          "half as much again is taken in, and never a half circle");
    const auto wrapped = enhance::wrappers();
    check(wrapped.size() == 6, "the wipe, the four places a camera's angle is read and the karts' detail");
}

// A word across the view keeps its shape in the middle, whatever it touches and however far it grows; a backdrop fills it.
void test_hud_banner() {
    hud::set_follows_world(nullptr);
    hud::set_place(hud::Place::edges);
    Gx g;
    g_test_widening = 1.0f;
    g.setup();
    g.quad(10, 180, 60, 260);     // 0: a portrait at the left
    g.quad(-31, 162, 641, 288);   // 1: START at rest
    g.quad(62, 170, 590, 280);    // 2: a copy of it as it fades, beside the portrait
    g.quad(0, 0, 608, 200);       // 3: a picture as wide as the view
    g.quad(-416, 182, 256, 267);  // 4: the copy on its way out at the left
    g.quad(457, 41, 602, 331);    // 5: the map
    for (const float y : {182.0f, 202.0f, 222.0f, 242.0f, 262.0f}) g.quad(304, y, 447, y + 6), g.quad(163, y, 304, y + 6);  // 6-15: the countdown's speed lines
    g.quad(90, 180, 150, 225);    // 16: another portrait, where they end
    g.quad(25, 300, 585, 364);    // 17: GOAL! at rest, and the award's title
    g.quad(0, 370, 560, 430);     // 18: a stripe from the view's edge
    auto f = g.end();
    if (!f || f->draws.size() != 19) return check(false, "nineteen draws");
    for (const size_t i : {0, 1, 2, 3, 4, 17, 18}) f->draws[i].textures[0] = 0;
    g_test_widening = 1.75f;
    hud::place(*f);
    const Span start = span_of(*f, 1), copy = span_of(*f, 2), back = span_of(*f, 3), side = span_of(*f, 0);
    check(close(start.x1 - start.x0, 672 / 1.75f) && close(start.x0 + start.x1, 304 + 304 + (610 - 608) / 1.75f), "START keeps its shape, in the middle");
    check(close(copy.x1 - copy.x0, 528 / 1.75f) && close((copy.x0 + copy.x1) / 2, 304 + (326 - 304) / 1.75f), "its copy stays with it");
    check(close(back.x0, 0) && close(back.x1, 608) && close(side.x0, 10 / 1.75f), "a backdrop still fills the view, and the portrait is at its edge");
    const Span leaving = span_of(*f, 4), map = span_of(*f, 5), line = span_of(*f, 6);
    check(close((leaving.x0 + leaving.x1) / 2, 304 + (-80 - 304) / 1.75f), "on its way out the copy moves on evenly");
    check(close(map.x1, 608 - 6 / 1.75f), "the map stays at its edge while the countdown's lines run to it");
    const Span portrait = span_of(*f, 16);
    check(close(portrait.x0, 90 / 1.75f) && close(portrait.x1, 150 / 1.75f), "and so does a portrait");
    check(close(line.x0, 304, 1.0f), "and they still start in the middle");
    const Span goal = span_of(*f, 17), stripe = span_of(*f, 18);
    check(close(goal.x1 - goal.x0, 560 / 1.75f) && close((goal.x0 + goal.x1) / 2, 304 + 1 / 1.75f), "GOAL! keeps its shape, in the middle");
    check(close(stripe.x0, 0) && close(stripe.x1, 560), "a stripe from the view's edge is left as it is");
    g_test_widening = 1.0f;
}

// Karts far off in full detail: each camera's distance is beyond every course while the game chooses, and its own after.
std::array<float, 2> g_detail_seen;
void test_whole_karts() {
    race(2, {kWhole, kHalf});
    pokef(cam(0) + 0x198, 3000.0f), pokef(cam(1) + 0x198, 1500.0f);
    rt::Cpu c = rt::new_cpu();
    const auto look = [](rt::Cpu&) { g_detail_seen = {peekf(cam(0) + 0x198), peekf(cam(1) + 0x198)}; };
    c.r[3] = kKartCtrl;
    enhance::with_whole_karts(c, look);
    check(g_detail_seen[0] == 3000.0f && g_detail_seen[1] == 1500.0f, "off, the game chooses by its own distances");
    enhance::set_whole_karts(true);
    enhance::with_whole_karts(c, look);
    check(g_detail_seen[0] >= 1e9f && g_detail_seen[1] >= 1e9f && peekf(cam(0) + 0x198) == 3000.0f && peekf(cam(1) + 0x198) == 1500.0f,
          "on, no kart is too far, and the cameras keep their own distances after");
    enhance::set_whole_karts(false);
    rt::poke32(kRaceMgrPtr, 0);
}

// The player's volumes, as the game's mixers see them: turned while one runs, and as they were after.
std::array<float, 17> g_heard;
void listen(rt::Cpu&) {
    for (unsigned i = 0; i < 16; ++i) g_heard[i] = peekf(0x80300000u + 28 + 108 * i);
    g_heard[16] = peekf(0x80310000u);
}
void test_sound_mix() {
    namespace mix = mkdd::sound_mix;
    rt::Cpu c = rt::new_cpu();
    for (unsigned i = 0; i < 16; ++i) pokef(0x80300000u + 28 + 108 * i, 0.5f + 0.01f * float(i));
    pokef(0x80310000u, 0.8f);
    mix::set_volumes(50, 25, 0);
    mix::mixed_at(c, listen, 0x80300000u + 28, 16, 108);
    bool right = g_heard[mix::kVoices] == 0.0f, kept = true;
    for (unsigned i = 0; i < 16; ++i) {
        if (i != mix::kVoices) right = right && close(g_heard[i], (0.5f + 0.01f * float(i)) * 0.25f, 1e-6f);
        kept = kept && peekf(0x80300000u + 28 + 108 * i) == 0.5f + 0.01f * float(i);
    }
    check(right && kept, "the effects at a quarter, the drivers silent, and the game's own volumes back after");
    mix::mixed_at(c, listen, 0x80310000u, 1, 0);
    check(close(g_heard[16], 0.4f, 1e-6f) && peekf(0x80310000u) == 0.8f, "the music at half");
    mix::set_volumes(100, 100, 100);
    mix::mixed_at(c, listen, 0x80310000u, 1, 0), mix::mixed_at(c, listen, 0x80300000u + 28, 16, 108);
    check(g_heard[16] == 0.8f && g_heard[3] == 0.53f, "at their usual volumes nothing is touched");
}

// The HUD smaller, and hidden while driving: a part at a side shrinks about its edge, the middle stays, and only a
// driven race hides anything.
void test_hud_size() {
    hud::set_widening_source([] { return g_test_widening; });
    hud::set_play_source([] { return true; });
    hud::set_follows_world(nullptr);
    const auto parts = [](Gx& g) {
        g.quad(20, 20, 120, 60);     // 0: top left
        g.quad(480, 400, 580, 440);  // 1: bottom right
        g.quad(254, 20, 354, 60);    // 2: top middle
        g.quad(20, 200, 120, 240);   // 3: the left, halfway down
        g.scissor(500, 100, 60, 60);
        g.quad(500, 100, 560, 160);  // 4: a pane with its clip, at the right
    };
    for (const hud::Place place : {hud::Place::edges, hud::Place::middle, hud::Place::stretched})
        for (const float aspect : {4.0f / 3.0f, 16.0f / 9.0f, 21.0f / 9.0f}) {
            hud::set_place(place);
            g_test_widening = aspect / (4.0f / 3.0f);
            Gx g;
            g.setup(), parts(g);
            auto plain = g.end();
            hud::set_size(0.5f);
            g.setup(), parts(g);
            auto small = g.end();
            hud::set_size(1.0f), hud::set_hidden(true), hud::set_driven(true);
            g.setup(), parts(g);
            auto hidden = g.end();
            hud::set_driven(false);
            g.setup(), parts(g);
            auto paused = g.end();
            hud::set_hidden(false);
            const std::string at = "HUD size, place " + std::to_string(int(place)) + " at " + std::to_string(aspect).substr(0, 4) + ": ";
            if (!plain || !small || !hidden || !paused || plain->draws.size() != 5 || small->draws.size() != 5 || hidden->draws.size() != 5 || paused->draws.size() != 5) {
                check(false, at + "the scenes record 5 draws");
                continue;
            }
            // Where the side it shrinks to is: the view's own edge, or the middle 4:3's.
            const float k = place == hud::Place::middle ? 1.0f / g_test_widening : 1.0f, left = 304 - 304 * k, right = 304 + 304 * k;
            const struct { size_t draw; float x, y; } sides[] = {{0, left, 0}, {1, right, 448}, {3, left, 220}, {4, right, 0}};
            for (const auto& s : sides) {
                const Span o = span_of(*plain, s.draw), n = span_of(*small, s.draw), od = span_down(*plain, s.draw), nd = span_down(*small, s.draw);
                check(close(n.x0, s.x + (o.x0 - s.x) / 2, 0.02f) && close(n.x1, s.x + (o.x1 - s.x) / 2, 0.02f) &&
                          close(nd.x0, s.y + (od.x0 - s.y) / 2, 0.02f) && close(nd.x1, s.y + (od.x1 - s.y) / 2, 0.02f),
                      at + "part " + std::to_string(s.draw) + " is half as large at its own edge: " + std::to_string(n.x0) + ".." + std::to_string(n.x1) + ", " +
                          std::to_string(nd.x0) + ".." + std::to_string(nd.x1));
                check(hidden->draws[s.draw].index_count == 0 && paused->draws[s.draw].index_count != 0, at + "hidden while driving, there when paused");
            }
            const Span o = span_of(*plain, 2), n = span_of(*small, 2);
            check(o.x0 == n.x0 && o.x1 == n.x1 && hidden->draws[2].index_count != 0, at + "the middle keeps its size, and is never hidden");
            const int32_t* c = small->draws[4].scissor;
            const Span clip = span_of(*small, 4), down = span_down(*small, 4);
            check(std::abs(float(c[0]) - clip.x0) <= 1.01f && std::abs(float(c[0] + c[2]) - clip.x1) <= 1.01f && std::abs(float(c[1]) - down.x0) <= 1.01f &&
                      std::abs(float(c[1] + c[3]) - down.x1) <= 1.01f,
                  at + "the pane's clip shrinks with it");
            for (auto* f : {&plain, &small, &hidden, &paused}) gx::recycle_frame(std::move(*f));
        }
    hud::set_place(hud::Place::edges);
}

// The HUD moved in from the screen's edges (a custom placement): the rule, then frames in play at
// 4:3 and widened, and not in play.
bool g_test_play = true;
void test_insets() {
    float dx = 0, dy = 0;
    check(hud::inset_of(0, 608, 0, 448, 20, 120, 20, 60, 0.1f, 0.05f, dx, dy) && close(dx, 60.8f) && close(dy, 22.4f),
          "insets: a part at the top left moves right and down");
    check(hud::inset_of(0, 608, 0, 448, 480, 580, 400, 440, 0.1f, 0.05f, dx, dy) && close(dx, -60.8f) && close(dy, -22.4f),
          "insets: a part at the bottom right moves left and up");
    check(hud::inset_of(0, 608, 0, 448, 20, 120, 200, 240, 0.1f, 0.05f, dx, dy) && close(dx, 60.8f) && dy == 0,
          "insets: a part at the left halfway down moves across only");
    check(!hud::inset_of(0, 608, 0, 448, 254, 354, 20, 60, 0.1f, 0.05f, dx, dy), "insets: a part in the middle third stays");
    check(!hud::inset_of(0, 608, 0, 448, 80, 306, 20, 60, 0.1f, 0.05f, dx, dy), "insets: a part reaching the middle from a side stays");
    check(!hud::inset_of(0, 608, 0, 448, 0, 608, 0, 40, 0.1f, 0.05f, dx, dy), "insets: a bar across the view stays");
    check(!hud::inset_of(0, 608, 0, 448, 20, 120, 20, 60, 0, 0, dx, dy), "insets: none, nothing moves");

    hud::set_widening_source([] { return g_test_widening; });
    hud::set_play_source([] { return g_test_play; });
    hud::set_follows_world(nullptr);
    const auto parts = [](Gx& g) {
        g.quad(20, 20, 120, 60);     // 0: top left
        g.quad(480, 400, 580, 440);  // 1: bottom right
        g.quad(254, 20, 354, 60);    // 2: top middle
        g.quad(20, 200, 120, 240);   // 3: the left, halfway down
    };
    for (const hud::Place place : {hud::Place::edges, hud::Place::stretched})
        for (const float aspect : {4.0f / 3.0f, 16.0f / 9.0f})
            for (const bool play : {true, false}) {
                hud::set_place(place);
                g_test_widening = aspect / (4.0f / 3.0f);
                g_test_play = play;
                Gx g;
                hud::set_insets(0, 0);
                g.setup(), parts(g);
                auto plain = g.end();
                hud::set_insets(0.1f, 0.05f);
                g.setup(), parts(g);
                auto moved = g.end();
                hud::set_insets(0, 0);
                const std::string at = std::string("insets ") + (place == hud::Place::edges ? "edges" : "stretched") + " at " +
                                       std::to_string(aspect).substr(0, 4) + (play ? ", in play: " : ", not in play: ");
                if (!plain || !moved || plain->draws.size() != 4 || moved->draws.size() != 4) {
                    check(false, at + "the scene records 4 draws");
                    continue;
                }
                const struct {
                    size_t draw;
                    float dx, dy;
                    const char* what;
                } expects[] = {{0, 60.8f, 22.4f, "the top left part"}, {1, -60.8f, -22.4f, "the bottom right part"},
                               {2, 0, 0, "the top middle part"}, {3, 60.8f, 0, "the left part halfway down"}};
                for (const auto& e : expects) {
                    const float ex = play ? e.dx : 0, ey = play ? e.dy : 0;
                    const Span ox = span_of(*plain, e.draw), nx = span_of(*moved, e.draw);
                    const Span oy = span_down(*plain, e.draw), ny = span_down(*moved, e.draw);
                    check(close(nx.x0 - ox.x0, ex, 0.05f) && close(nx.x1 - ox.x1, ex, 0.05f) && close(ny.x0 - oy.x0, ey, 0.05f) &&
                              close(ny.x1 - oy.x1, ey, 0.05f),
                          at + e.what + " moves by " + std::to_string(ex) + ", " + std::to_string(ey) + " (is " + std::to_string(nx.x0 - ox.x0) +
                              ", " + std::to_string(ny.x0 - oy.x0) + ")");
                }
                gx::recycle_frame(std::move(plain));
                gx::recycle_frame(std::move(moved));
            }
    hud::set_play_source(nullptr);
    g_test_widening = 1.0f;
}

unsigned shape_calls = 0;
void test_confirming_shape() {
    if (!gx::early_frame_end()) return;
    hud::set_place(hud::Place::stretched);
    hud::set_widening_source([] { ++shape_calls; return g_test_widening; });
    gx::set_copy_kept(true);
    Gx g;
    g.setup();
    g_test_widening = 1.5f;
    for (unsigned i = 0; i < 4; ++i) g.quad(20, 20, 100, 60), g.end();
    g.quad(20, 20, 100, 60);
    gx::request_frame_end(64 << 8);
    g.BP(0x45, 2);
    const auto foretold = gx::next_frame(0);
    check(foretold && foretold->foretold && foretold->widening == 1.5f, "early frame keeps its recorded shape");
    const unsigned calls = shape_calls;
    g_test_widening = 1.0f;  // the game has changed scene before making the real copy
    const auto real = g.end();
    check(real && real->confirming && real->widening == 1.5f, "real copy keeps the earlier picture's shape");
    check(shape_calls == calls, "a confirming copy never advances camera settings twice");
    g.quad(20, 20, 100, 60);
    const auto next = g.end();
    check(next && !next->confirming && next->widening == 1 && shape_calls == calls + 1,
          "the next drawn frame takes the new scene's shape");
    gx::set_copy_kept(false);
    hud::set_widening_source(nullptr);
}

void test_partial_matrix() {
    Gx g;
    g.setup();
    const float view[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    gx::matrix_loaded(0, g.xf, 0x80001000, view);
    g.quad(20, 20, 100, 60);
    // Rewrite just the translation, including a neighbouring slot. Neither
    // matrix is any longer the complete matrix described by the old tag.
    gx::matrix_loaded(12, g.xf, 0x80002000, view);
    g.xf[11] = f2u(3);
    gx::xf_changed(11, 2);
    g.quad(120, 20, 200, 60);
    gx::matrix_loaded(0, g.xf, 0x80003000, view);
    g.quad(220, 20, 300, 60);
    const auto f = g.end();
    check(f && f->draws.size() == 3, "partial matrix writes keep separate recorded states");
    if (!f || f->draws.size() != 3) return;
    const auto& before = f->state_info[f->draws[0].state];
    const auto& partial = f->state_info[f->draws[1].state];
    const auto& after = f->state_info[f->draws[2].state];
    check(before.load[0] != gx::kNoLoad, "the first draw retains its original matrix tag");
    check(partial.load[0] == gx::kNoLoad && partial.load[1] == gx::kNoLoad && f->draws[1].tag == 0,
          "partial writes invalidate every overlapping matrix tag");
    check(after.load[0] != gx::kNoLoad && f->loads[after.load[0]].tag == 0x80003000,
          "a subsequent complete load installs a fresh tag");
}

const rt::FunctionEntry kNoFunctions[] = {{0x80004000u, [](rt::Cpu&) {}}};

// A frame buffer's lines, as the copy's vertical scale makes them: GXGetNumXfbLines' count, never one more (the
// line after a frame buffer is the game's own memory).
void test_frame_buffer_lines() {
    struct Case {
        uint32_t lines, step, made;
    };
    // PAL's 448 to 528 and to 573, a step that divides the height (one more: 512, not 511), a half-height EFB's 228 to
    // 455, and no scaling.
    for (const Case& k : {Case{448, 217, 528}, Case{448, 200, 573}, Case{480, 240, 512}, Case{228, 128, 455}, Case{448, 256, 448}}) {
        Gx g;
        g.setup(), g.view(0, 0, 640, 480), g.scissor(0, 0, 640, 480), g.perspective();
        g.quad(-0.5f, -0.5f, 0.5f, 0.5f);
        const auto f = g.end(k.lines, k.step);
        const uint32_t made = f && !f->copies.empty() ? f->copies.back().dest_height : 0;
        check(made == k.made, std::to_string(k.lines) + " lines at 256/" + std::to_string(k.step) + ": " + std::to_string(made) + " in the frame buffer, not " +
                                  std::to_string(k.made));
    }
}

void test_texture_expiry() {
    gx::Frame frame;
    uint32_t bp[256]{};
    bp[0x88] = (6u << 20) | (3u << 10) | 3u;  // a 4x4 RGBA8 texture
    const auto use = [&](uint32_t address) {
        bp[0x94] = address >> 5;
        uint32_t width = 0, height = 0;
        return gx::texture_for(bp, 0, frame, width, height);
    };
    const auto released = [&](int32_t id) {
        return std::find(frame.released.begin(), frame.released.end(), id) != frame.released.end();
    };
    constexpr uint32_t kBase = 0x54000;
    const int32_t idle = use(kBase), active = use(kBase + 64);
    const int32_t idle_copy = gx::texture_from_copy(kBase + 128, 4, 4, 6, frame);
    const int32_t active_copy = gx::texture_from_copy(kBase + 192, 4, 4, 6, frame);
    for (unsigned i = 0; i < 300; ++i) gx::textures_end_frame(frame);
    check(use(kBase + 64) == active && use(kBase + 192) == active_copy, "a later cache hit refreshes both kinds of texture");
    for (unsigned i = 0; i < 300; ++i) gx::textures_end_frame(frame);
    check(!released(idle) && !released(idle_copy), "unused texture entries are retained for 600 frames");
    gx::textures_end_frame(frame);
    check(released(idle), "unused texture entries are released on frame 601");
    // An EFB copy exists only on the GPU (its memory never got the copy's texels): unused, it stays
    // while its memory holds what it did.
    check(!released(idle_copy), "an unused EFB copy whose memory is unchanged is kept");
    check(!released(active) && !released(active_copy), "refreshed texture entries keep their own deadline");
    for (unsigned i = 0; i < 299; ++i) gx::textures_end_frame(frame);
    check(!released(active) && !released(active_copy), "refreshed entries remain until 600 frames after their hit");
    gx::textures_end_frame(frame);
    check(released(active), "refreshed entries expire on their new deadline");
    check(!released(active_copy), "a refreshed EFB copy with unchanged memory is kept past its deadline");
    for (unsigned i = 0; i < 1200; ++i) gx::textures_end_frame(frame);
    check(!released(idle_copy) && !released(active_copy), "unchanged EFB copies are kept however long they go unused");
    // The game writes over one copy's memory: it can never be found again, so it goes at a sweep.
    rt::guest_ptr(0x80000000u | (kBase + 192))[5] ^= 0x5Au;
    for (unsigned i = 0; i < 601; ++i) gx::textures_end_frame(frame);
    check(released(active_copy), "an unused EFB copy goes once its memory has changed");
    check(!released(idle_copy), "...and only that one");
    check(use(kBase + 128) == idle_copy, "an EFB copy kept unused is found again at its address");
}

void test_indexed_tiles() {
    // Exercise the expanded palette with right and bottom clipped tiles,
    // including a C4 row whose last pixel uses only the high nibble.
    for (unsigned format : {8u, 9u}) {
        const bool four_bit = format == 8;
        const unsigned tile_height = four_bit ? 8 : 4;
        const unsigned row_bytes = four_bit ? 4 : 8;
        const unsigned width = four_bit ? 11 : 35;
        const unsigned height = four_bit ? 9 : 31;
        const unsigned tile_columns = (width + 7) / 8;
        std::vector<uint8_t> src(gx::texture_bytes(format, width, height));
        for (unsigned i = 0; i < src.size(); ++i) src[i] = uint8_t(i * 47 + 17);
        std::array<uint8_t, 512> palette{};
        for (unsigned i = 0; i < 256; ++i) {
            palette[2 * i] = uint8_t(255 - i);
            palette[2 * i + 1] = uint8_t(i);
        }
        std::vector<uint8_t> image(width * height * 4 + 8, 0xCB);
        gx::decode_texture(format, src.data(), width, height, palette.data(), 0, image.data() + 4);
        bool match = true;
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const unsigned tile = (y / tile_height) * tile_columns + x / 8;
                const unsigned row = tile * 32 + (y % tile_height) * row_bytes;
                const unsigned value = four_bit ? (src[row + (x % 8) / 2] >> ((x & 1) ? 0 : 4)) & 15
                                                : src[row + x % 8];
                const uint8_t index = uint8_t(value);
                const uint8_t expected[] = {index, index, index, uint8_t(255 - index)};
                match &= std::memcmp(expected, image.data() + 4 + (y * width + x) * 4, sizeof expected) == 0;
            }
        }
        check(match, four_bit ? "GX C4 clipped tile palette lookup" : "GX C8 clipped tile palette lookup");
        for (unsigned i = 0; i < 4; ++i)
            check(image[i] == 0xCB && image[image.size() - i - 1] == 0xCB,
                  "GX indexed decode stays inside the output rectangle");
    }
}

void test_cmpr_palette_modes() {
    // A 7x5 tile clips the right and bottom blocks. The selector row visits
    // all four palette entries, including the transparent averaged colour.
    const std::array<uint8_t, 32> src{
        0xf8, 0x00, 0x00, 0x1f, 0x1b, 0x1b, 0x1b, 0x1b,
        0x00, 0x1f, 0xf8, 0x00, 0x1b, 0x1b, 0x1b, 0x1b,
        0x07, 0xe0, 0x07, 0xe0, 0x1b, 0x1b, 0x1b, 0x1b,
        0x00, 0x1f, 0xf8, 0x00, 0xff, 0xff, 0xff, 0xff,
    };
    constexpr uint8_t colors[4][4][4] = {
        {{255, 0, 0, 255}, {0, 0, 255, 255}, {159, 0, 95, 255}, {95, 0, 159, 255}},
        {{0, 0, 255, 255}, {255, 0, 0, 255}, {127, 0, 127, 255}, {127, 0, 127, 0}},
        {{0, 255, 0, 255}, {0, 255, 0, 255}, {0, 255, 0, 255}, {0, 255, 0, 0}},
        {{127, 0, 127, 0}, {127, 0, 127, 0}, {127, 0, 127, 0}, {127, 0, 127, 0}},
    };
    std::array<uint8_t, 7 * 5 * 4 + 2> image{};
    image.front() = 0xa5;
    image.back() = 0x5a;
    gx::decode_texture(14, src.data(), 7, 5, nullptr, 0, image.data() + 1);
    bool match = true;
    for (unsigned y = 0; y < 5; ++y) {
        for (unsigned x = 0; x < 7; ++x) {
            const unsigned block = (y / 4) * 2 + x / 4;
            match &= std::memcmp(image.data() + 1 + (y * 7 + x) * 4, colors[block][x % 4], 4) == 0;
        }
    }
    check(match, "CMPR opaque and transparent palette modes in clipped blocks");
    check(image.front() == 0xa5 && image.back() == 0x5a, "CMPR decode stays inside the output rectangle");
}

void test_rgb16_tiles() {
    // Each 4x4 block has the same four source words, shifted by one entry
    // between blocks. Compare the whole 7x5 image, including clipped edges.
    constexpr std::array<uint16_t, 4> words{0xf800, 0x07e0, 0x481f, 0x8000};
    constexpr uint8_t expected[2][4][4] = {
        {{255, 0, 0, 255}, {0, 255, 0, 255}, {74, 0, 255, 255}, {132, 0, 0, 255}},
        {{247, 0, 0, 255}, {119, 238, 0, 0}, {136, 17, 255, 146}, {0, 0, 0, 255}},
    };
    std::array<uint8_t, 128> src{};
    for (unsigned block = 0; block < 4; ++block) {
        for (unsigned i = 0; i < 16; ++i) {
            const uint16_t word = words[(block + i) % words.size()];
            src[block * 32 + i * 2] = uint8_t(word >> 8);
            src[block * 32 + i * 2 + 1] = uint8_t(word);
        }
    }
    for (unsigned format = 4; format <= 5; ++format) {
        std::array<uint8_t, 7 * 5 * 4 + 2> image{};
        image.front() = 0xa5;
        image.back() = 0x5a;
        gx::decode_texture(format, src.data(), 7, 5, nullptr, 0, image.data() + 1);
        bool match = true;
        for (unsigned y = 0; y < 5; ++y) {
            for (unsigned x = 0; x < 7; ++x) {
                const unsigned block = (y / 4) * 2 + x / 4;
                const unsigned index = (block + x) % 4;
                match &= std::memcmp(image.data() + 1 + (y * 7 + x) * 4, expected[format - 4][index], 4) == 0;
            }
        }
        check(match, format == 4 ? "RGB565 full and clipped tiles" : "RGB5A3 full and clipped tiles");
        check(image.front() == 0xa5 && image.back() == 0x5a, "16-bit texture decode stays inside the output rectangle");
    }
}

void test_rgba8_tiles() {
    // A 7x6 image has one full tile and three clipped tiles. Fill the AR and
    // GB planes with different bytes and check every channel and output guard.
    constexpr unsigned width = 7, height = 6;
    std::array<uint8_t, 4 * 64> src{};
    for (unsigned i = 0; i < src.size(); ++i) src[i] = uint8_t(i);
    std::array<uint8_t, width * height * 4 + 2> image{};
    image.front() = 0xD1;
    image.back() = 0xE2;
    gx::decode_texture(6, src.data(), width, height, nullptr, 0, image.data() + 1);

    bool pixels_match = true;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const unsigned tile = (y / 4) * 2 + x / 4;
            const unsigned ar = tile * 64 + ((y % 4) * 4 + x % 4) * 2;
            const uint8_t expected[] = {src[ar + 1], src[ar + 32], src[ar + 33], src[ar]};
            pixels_match &= std::memcmp(expected, image.data() + 1 + (y * width + x) * 4, sizeof expected) == 0;
        }
    }
    check(pixels_match, "full and clipped GX RGBA8 tiles produce the same channel order");
    check(image.front() == 0xD1 && image.back() == 0xE2, "GX RGBA8 decode stays inside the output rectangle");
}

// The intensity formats and the palettes' three, against a plain reading of each texel: whole tiles
// (taken many texels at a time) and clipped ones.
void test_tiles_against_texels() {
    constexpr unsigned width = 27, height = 21;
    const auto nibble = [](unsigned v) { return uint8_t((v & 15) * 17); };
    const auto five = [](unsigned v) { return uint8_t((v & 31) << 3 | (v & 31) >> 2); };
    const auto six = [](unsigned v) { return uint8_t((v & 63) << 2 | (v & 63) >> 4); };
    const auto three = [](unsigned v) { return uint8_t((v & 7) << 5 | (v & 7) << 2 | (v & 7) >> 1); };
    std::array<uint8_t, 512> palette{};
    uint32_t seed = 12345;
    const auto next = [&seed] { return uint8_t((seed = seed * 1664525u + 1013904223u) >> 24); };
    for (uint8_t& b : palette) b = next();
    for (const unsigned format : {0u, 1u, 2u, 3u, 8u, 9u})
        for (unsigned tf = 0; tf < (format >= 8 ? 3u : 1u); ++tf) {
            const unsigned tile_w = format == 3 ? 4 : 8, tile_h = format == 0 || format == 8 ? 8 : 4, across = (width + tile_w - 1) / tile_w;
            std::vector<uint8_t> src(gx::texture_bytes(format, width, height));
            for (uint8_t& b : src) b = next();
            std::vector<uint8_t> image(width * height * 4 + 2, 0x77);
            gx::decode_texture(format, src.data(), width, height, palette.data(), tf, image.data() + 1);
            unsigned wrong = 0;
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x) {
                    const uint8_t* tile = src.data() + 32 * (y / tile_h * across + x / tile_w);
                    const unsigned i = y % tile_h * tile_w + x % tile_w;
                    const unsigned four = tile[i / 2] >> (i & 1 ? 0 : 4) & 15;
                    uint8_t want[4];
                    const auto intensity = [&](uint8_t v, uint8_t a) { want[0] = want[1] = want[2] = v, want[3] = a; };
                    if (format == 0) intensity(nibble(four), nibble(four));
                    else if (format == 1) intensity(tile[i], tile[i]);
                    else if (format == 2) intensity(nibble(tile[i]), nibble(tile[i] >> 4u));
                    else if (format == 3) intensity(tile[2 * i + 1], tile[2 * i]);
                    else {
                        const unsigned index = format == 8 ? four : tile[i], v = unsigned(palette[2 * index]) << 8 | palette[2 * index + 1];
                        if (tf == 0) intensity(uint8_t(v), uint8_t(v >> 8));
                        else if (tf == 1) want[0] = five(v >> 11), want[1] = six(v >> 5), want[2] = five(v), want[3] = 255;
                        else if (v & 0x8000) want[0] = five(v >> 10), want[1] = five(v >> 5), want[2] = five(v), want[3] = 255;
                        else want[0] = nibble(v >> 8), want[1] = nibble(v >> 4), want[2] = nibble(v), want[3] = three(v >> 12);
                    }
                    wrong += std::memcmp(want, image.data() + 1 + 4 * (y * width + x), 4) != 0;
                }
            check(wrong == 0 && image.front() == 0x77 && image.back() == 0x77, "GX tiles decoded many texels at a time are the texels one by one");
        }
    // CMPR: four 4x4 blocks a tile, each two colours, two more made of them, and two bits a texel.
    const unsigned across = (width + 7) / 8;
    std::vector<uint8_t> src(gx::texture_bytes(14, width, height)), image(width * height * 4);
    for (uint8_t& b : src) b = next();
    gx::decode_texture(14, src.data(), width, height, nullptr, 0, image.data());
    unsigned wrong = 0;
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            const uint8_t* block = src.data() + 32 * (y / 8 * across + x / 8) + 8 * (y % 8 / 4 * 2 + x % 8 / 4);
            const unsigned v0 = unsigned(block[0]) << 8 | block[1], v1 = unsigned(block[2]) << 8 | block[3];
            const unsigned index = unsigned(block[4 + y % 4]) >> (6 - 2 * (x % 4)) & 3;
            const uint8_t a[3] = {five(v0 >> 11), six(v0 >> 5), five(v0)}, b[3] = {five(v1 >> 11), six(v1 >> 5), five(v1)};
            uint8_t want[4] = {0, 0, 0, uint8_t(index == 3 && v0 <= v1 ? 0 : 255)};
            for (unsigned k = 0; k < 3; ++k)
                want[k] = index == 0 ? a[k] : index == 1 ? b[k] : v0 <= v1 ? uint8_t((a[k] + b[k]) / 2)
                        : index == 2 ? uint8_t((a[k] * 5 + b[k] * 3) / 8) : uint8_t((a[k] * 3 + b[k] * 5) / 8);
            wrong += std::memcmp(want, image.data() + 4 * (y * width + x), 4) != 0;
        }
    check(wrong == 0, "CMPR rows decoded together are the texels one by one");
}

}  // namespace

int main() {
    qilin::set_running_build(*qilin::build_named("GM4E01"));  // the natives' places: the supported build's (builds.hpp)
    test_rgba8_tiles();
    test_tiles_against_texels();
    test_rgb16_tiles();
    test_cmpr_palette_modes();
    test_indexed_tiles();
    rt::init({kNoFunctions, {}});  // guest memory
    gx::set_rendering(true);       // (frames are kept for whoever takes them: here, the test)
    test_game_side();
    test_draw_distance();
    test_hud();
    test_insets();
    test_hud_size();
    test_hud_banner();
    test_sound_mix();
    test_race_readouts();
    test_camera_view();
    test_whole_karts();
    test_confirming_shape();
    test_partial_matrix();
    test_frame_buffer_lines();
    test_texture_expiry();
    if (g_failures) {
        std::printf("enhance_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("enhance_test: all checks passed");
    return 0;
}
