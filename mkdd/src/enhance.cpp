// What the picture and frame-rate options need from inside the game
// (docs/enhancements.md has the evidence for every address here).
//
// The picture's shape. The game has one source for its cameras' aspect ratio:
// SystemData's scAspect (608/448, the whole screen and each quarter of it) and
// scAspectDiv2 (608/223, half the screen), two floats its static constructor
// computes from the viewport sizes, read only through System's three getters.
// KartCam::DoPort copies a getter's value into each camera when a race is set
// up or reset; the projection (GrafPort::setPort), the camera's clipper
// (KartCam::CheckClipper, every tick), the screen positions the HUD follows
// karts by (SiUtil::getScreenPos) and the lens flare (TFlareLine) all take it
// from there. So Hor+ is the getters' value times how much wider the picture is
// shown, with the vertical field of view, the 608x448 frame and everything
// drawn flat into it left alone: the display stretches the frame, as a
// widescreen TV does an anamorphic picture, and hud.cpp puts the flat parts
// back in proportion.
//
// Threads: the settings arrive on the main thread (set_aspect) and the frame's
// shape is read there (shown_aspect); the game's thread takes a change up at
// the end of its pass's drawing (frame_drawn, from JFWDisplay::endRender in
// vi.cpp), so the cameras never change under a frame being drawn, and only the
// game's thread writes them. The shape the frame was drawn with is published
// then for the GPU thread, whose recorder ends the frame a little later
// (end_frame, through hud.cpp): it reads that and touches no game memory.
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <unordered_map>

#include "build.hpp"
#include "enhance.hpp"
#include "hud.hpp"
#include "interp.hpp"
#include "race_readouts.hpp"

namespace mkdd::enhance {

namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// These places are fixed for a build. The frame and native getters are hot paths,
// so resolve their addresses only when this thread first sees the build.
struct Places {
    const qilin::Build* build = nullptr;
    uint32_t aspect = 0, half_aspect = 0, display = 0, race_manager = 0, kart_controller = 0;
};
const Places& places() {
    static thread_local Places cached;
    const auto& selected = build::current();
    if (cached.build != &selected) {
        cached = {&selected, build::at("scAspect__10SystemData"), build::at("scAspectDiv2__10SystemData"),
                  build::at_if_sure("mspDisplay__6System"), build::at("sRaceManager__7RaceMgr"), build::at("mCtrl__8KartCtrl")};
    }
    return cached;
}

constexpr uint32_t kDrawInterval = 0x38;  // JFWDisplay: draw every n-th pass of the main loop (8007ADB4)
constexpr uint32_t kRaceInfo = 0x38;      // RaceMgr: its RaceInfo
constexpr uint32_t kCameraCount = 0x20;   // RaceInfo: cameras (a signed half word; 80189280)
constexpr uint32_t kCameras = 0x200;      // KartCtrl: KartCam* for each camera (802A0278)
constexpr uint32_t kCameraFar = 0x154;    // KartCam: copied to the clipper and used by GrafPort
constexpr uint32_t kCameraAspect = 0x168; // KartCam: the aspect DoPort gave it (8029E194)
constexpr uint32_t kCameraFovy = 0x148;   // KartCam: its angle of view up and down, in degrees (802B3544)
constexpr uint32_t kCameraDetail = 0x198;  // KartCam: how far off a kart is given its plainer model (802B0ECC)
constexpr uint32_t kCameraKart = 0xE3;    // KartCam: the kart it follows (802B358C)
constexpr uint32_t kBodies = 0xA0;        // KartCtrl: KartBody* for each kart (GetCarSpeed, 802B146C)
constexpr uint32_t kBodyState = 0x578, kBodyHeld = 0x200, kBodySpeed = 0x444;  // KartBody: the same function's
constexpr float kKmh = 2.16f / 2;         // units a frame as km/h, as the race's own meter shows them: that function's factor, then half (Race2D, 8014A350)
constexpr uint32_t kPortFovy = 0xBC;      // GrafPort: what its projection is made with (802B3370)

constexpr float kOriginal = 4.0f / 3.0f;  // the shape the unwidened frame is shown at

std::atomic<float> g_wanted{1.0f};  // the settings' (main thread)
std::atomic<float> g_shown{1.0f};   // the newest finished frame's
// What the getters give and the cameras hold: read on the game's thread, set where the frame ends
// (the GPU thread's decode): atomic, so the two never race on it.
std::atomic<float> g_widening{1.0f};
std::atomic<float> g_current{1.0f};  // the same value published for the renderer's thread
// The newest frame's, as its drawing ended (frame_drawn, the game's thread): its shape, and
// whether a race was on, for the GPU thread's end of it (end_frame, hud.cpp's sources).
std::atomic<float> g_frame_shape{1.0f};
std::atomic<bool> g_frame_race{false};

std::atomic<unsigned> g_distance{1};
struct CameraDistance {
    float original, extended;
};
// Keep the snapshot with the camera while it belongs to this race, including
// when it moves to another view or is temporarily outside the active views.
std::unordered_map<uint32_t, CameraDistance> g_camera_distances;
uint32_t g_distance_race = 0;

float peekf(uint32_t a) { return std::bit_cast<float>(rt::peek32(a)); }
void pokef(uint32_t a, float f) { rt::poke32(a, std::bit_cast<uint32_t>(f)); }
bool in_ram(uint32_t a) { return a >= 0x80000000u && a < 0x81800000u - 0x200u; }

void give(Cpu& c, float f) { c.ps0[1] = c.ps1[1] = f; }  // lfs f1 fills both halves

// 801D0F50, 801D0F58, 801D0F60: each a load of the float and a return.
void getPerspAspect(Cpu& c) { give(c, peekf(places().aspect) * g_widening.load(std::memory_order_relaxed)); }
void getPerspAspectDiv2(Cpu& c) { give(c, peekf(places().half_aspect) * g_widening.load(std::memory_order_relaxed)); }
void getPerspAspectDiv4(Cpu& c) { give(c, peekf(places().aspect) * g_widening.load(std::memory_order_relaxed)); }

const build::Native kReplacements[] = {
    {"getPerspAspect__6SystemFv", getPerspAspect, "System::getPerspAspect"},
    {"getPerspAspectDiv2__6SystemFv", getPerspAspectDiv2, "System::getPerspAspectDiv2"},
    {"getPerspAspectDiv4__6SystemFv", getPerspAspectDiv4, "System::getPerspAspectDiv4"},
};

// TWipeCircle::drawBufferImage(JUTTexture*, TBox2<f>& circle, TBox2<f>& view) (80278978), the
// iris wipe: one quad over the whole view, its texture (a disc) laid over the circle's box, so
// texture coordinates outside the box clamp to the disc's black surround. The box is square in
// the 608x448 frame, which a widened picture shows stretched: an ellipse. Drawn with the box
// narrowed by the widening about its own centre, it is round again, and the quad still covers
// the view. The box is the caller's (TWipeCircle::drawMain's stack), put back after.
constexpr const char* kWipeCircle = "drawBufferImage__11TWipeCircleFP10JUTTextureRQ29JGeometry8TBox2<f>RQ29JGeometry8TBox2<f>";
void wipe_circle(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at(kWipeCircle));
    const float drawn = in_race() ? g_widening.load(std::memory_order_relaxed) : 1.0f;
    const uint32_t box = c.r[5];
    if (drawn == 1.0f || !in_ram(box)) return original(c);
    const float x0 = peekf(box), x1 = peekf(box + 8);
    const float middle = (x0 + x1) * 0.5f, half = (x1 - x0) * 0.5f / drawn;
    pokef(box, middle - half), pokef(box + 8, middle + half);
    original(c);
    pokef(box, x0), pokef(box + 8, x1);
}
// A wider or narrower look ahead (set_camera_view): the cameras' angle scaled where it is read, never where the game
// keeps it, which moves it itself from frame to frame: the projection a view is drawn with, the clipper that leaves out
// what is outside it, and the angle the effects that follow a camera ask for.
std::atomic<float> g_view{1.0f};
void with_view(Cpu& c, rt::GuestFn original, uint32_t at) {
    const float view = g_view.load(std::memory_order_relaxed);
    const float own = view != 1.0f && in_ram(at) ? peekf(at) : 0.0f;
    if (!(own >= 10.0f && own <= 120.0f)) return original(c);
    pokef(at, seen_angle(own, view));
    original(c);
    pokef(at, own);
}
void port_set(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at("setPort__8GrafPortFv"));
    with_view(c, original, c.r[3] + kPortFovy);
}
void clipper_set(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at("SetClipper__7KartCamFv"));
    with_view(c, original, c.r[3] + kCameraFovy);
}
void clipper_checked(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at("CheckClipper__7KartCamFv"));
    with_view(c, original, c.r[3] + kCameraFovy);
}
void camera_angle(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at("GetCamFovy__8KartCtrlFi"));
    original(c);
    const float view = g_view.load(std::memory_order_relaxed), own = float(c.ps0[1]);
    if (view != 1.0f && own >= 10.0f && own <= 120.0f) give(c, seen_angle(own, view));
}
// Every kart at the detail of a near one (set_whole_karts): KartCtrl::DoLod gives a kart its plainer model when it is
// further from a camera than that camera says; while it looks, each says further than any course reaches.
std::atomic<bool> g_whole_karts{false};
void kart_detail(Cpu& c) {
    static const rt::GuestFn original = rt::wrapped(build::at("DoLod__8KartCtrlFv"));
    with_whole_karts(c, original);
}
const build::Native kWrappers[] = {
    {kWipeCircle, wipe_circle, "TWipeCircle::drawBufferImage"},
    {"setPort__8GrafPortFv", port_set, "GrafPort::setPort"},
    {"SetClipper__7KartCamFv", clipper_set, "KartCam::SetClipper"},
    {"CheckClipper__7KartCamFv", clipper_checked, "KartCam::CheckClipper"},
    {"GetCamFovy__8KartCtrlFi", camera_angle, "KartCtrl::GetCamFovy"},
    {"DoLod__8KartCtrlFv", kart_detail, "KartCtrl::DoLod"},
};

// A race in progress holds copies of the getters' values: each camera's is
// rescaled, and its clipper follows at the camera's next step (CheckClipper
// compares). RaceMgr's constructor makes KartCtrl and its cameras before it
// returns (801880A0, 801880AC), and no frame ends inside it, so at a frame's
// end a race's pointers are whole; what they hold is still checked, because a
// wrong one would be a write into something else.
void rescale_cameras(float change, unsigned distance) {
    const Places& addresses = places();
    const uint32_t race = rt::peek32(addresses.race_manager);
    if (race != g_distance_race) {
        g_camera_distances.clear();
        g_distance_race = race;
    }
    if (!race) return;
    const uint32_t ctrl = rt::peek32(addresses.kart_controller);
    const uint32_t info = in_ram(race) ? rt::peek32(race + kRaceInfo) : 0;
    if (!in_ram(info) || !in_ram(ctrl)) {
        // (This race keeps its shape, the next one has the new one: no reason to end the game.)
        if (change != 1.0f)
            rt::log("enhance: a race is on (RaceMgr %08X) but KartCtrl is %08X: its cameras keep their shape", race, ctrl);
        return;
    }
    const int count = static_cast<int16_t>(rt::peek16(info + kCameraCount));
    for (int i = 0; i < std::min(count, 4); ++i) {
        const uint32_t cam = rt::peek32(ctrl + kCameras + 4 * static_cast<uint32_t>(i));
        const float now = in_ram(cam) ? peekf(cam + kCameraAspect) : 0.0f;
        if (!(now > 0.5f && now < 16.0f)) {
            if (change != 1.0f)
                rt::log("enhance: camera %d (%08X) has aspect %g: not a KartCam, left as it is", i, cam, double(now));
            continue;
        }
        if (change != 1.0f) pokef(cam + kCameraAspect, now * change);
        const float far_plane = peekf(cam + kCameraFar);
        const auto saved = g_camera_distances.find(cam);
        const float original = saved != g_camera_distances.end() && saved->second.extended == far_plane ? saved->second.original : far_plane;
        const float extended = original * float(distance);
        if (!(original > 0.0f && std::isfinite(extended))) {
            g_camera_distances.erase(cam);
            continue;
        }
        if (far_plane != extended) pokef(cam + kCameraFar, extended);
        if (distance == 1) g_camera_distances.erase(cam);
        else g_camera_distances.insert_or_assign(cam, CameraDistance{original, extended});
    }
}

// How fast each view's kart goes, for the readout: as KartCtrl::GetCarSpeed has it.
void note_speeds(bool race) {
    const Places& addresses = places();
    const uint32_t ctrl = race ? rt::peek32(addresses.kart_controller) : 0, manager = race ? rt::peek32(addresses.race_manager) : 0;
    const uint32_t info = in_ram(manager) ? rt::peek32(manager + kRaceInfo) : 0;
    const int count = in_ram(info) && in_ram(ctrl) ? std::clamp(int(static_cast<int16_t>(rt::peek16(info + kCameraCount))), 0, 4) : 0;
    for (int i = 0; i < count; ++i) {
        const uint32_t cam = rt::peek32(ctrl + kCameras + 4 * uint32_t(i)), kart = in_ram(cam) ? *rt::guest_ptr(cam + kCameraKart) : 255;
        const uint32_t body = kart < 8 ? rt::peek32(ctrl + kBodies + 4 * kart) : 0;
        const float speed = !in_ram(body) ? -1.0f : rt::peek32(body + kBodyState) & kBodyHeld ? 0.0f : std::fabs(peekf(body + kBodySpeed)) * kKmh;
        readouts::g_kmh[size_t(i)].store(speed < 1000.0f ? speed : -1.0f, std::memory_order_relaxed);
    }
    readouts::g_views.store(unsigned(count), std::memory_order_release);
}

}  // namespace

void set_aspect(float aspect, Hud hud) {
    g_wanted.store(std::clamp(aspect / kOriginal, 1.0f, 3.0f), std::memory_order_relaxed);  // 4:1 over 4:3 is 3
    hud::set_place(hud == Hud::edges ? hud::Place::edges : hud == Hud::middle ? hud::Place::middle : hud::Place::stretched);
    hud::set_widening_source(end_frame);
    hud::set_play_source(frame_in_race);
}

float seen_angle(float degrees, float view) {
    constexpr float kRadians = 3.14159265f / 180.0f;
    return std::min(std::atan(std::tan(degrees * 0.5f * kRadians) * view) * 2.0f / kRadians, 130.0f);
}
void set_camera_view(unsigned percent) { g_view.store(float(std::clamp(percent, 50u, 200u)) / 100.0f, std::memory_order_relaxed); }

void set_whole_karts(bool on) { g_whole_karts.store(on, std::memory_order_relaxed); }
void with_whole_karts(Cpu& c, rt::GuestFn original) {
    if (!g_whole_karts.load(std::memory_order_relaxed)) return original(c);
    const uint32_t ctrl = c.r[3];
    std::array<uint32_t, 4> at{};
    std::array<float, 4> own{};
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t cam = in_ram(ctrl) ? rt::peek32(ctrl + kCameras + 4 * i) : 0;
        if (!in_ram(cam) || std::find(at.begin(), at.end(), cam + kCameraDetail) != at.end()) continue;
        own[i] = peekf(cam + kCameraDetail);
        if (!(own[i] > 0.0f && own[i] < 1e9f)) continue;
        at[i] = cam + kCameraDetail;
        pokef(at[i], 1e9f);
    }
    original(c);
    for (size_t i = 0; i < 4; ++i)
        if (at[i]) pokef(at[i], own[i]);
}
void set_draw_distance(unsigned multiplier) {
    g_distance.store(std::clamp(multiplier, 1u, 16u), std::memory_order_relaxed);
}

float shown_aspect() { return kOriginal * g_shown.load(std::memory_order_relaxed); }

bool in_race() { return rt::peek32(places().race_manager) != 0; }
float widening() { return g_current.load(std::memory_order_relaxed); }

float end_frame() {
    const float drawn = g_frame_shape.load(std::memory_order_acquire);
    g_shown.store(drawn, std::memory_order_relaxed);
    return drawn;
}
bool frame_in_race() { return g_frame_race.load(std::memory_order_relaxed); }

float frame_drawn() {
    const bool race = in_race();
    mtxtag::note_wheels(race);
    note_speeds(race);
    const float widening = g_widening.load(std::memory_order_relaxed);
    const float drawn = race ? widening : 1.0f;
    g_frame_race.store(race, std::memory_order_relaxed);
    g_frame_shape.store(drawn, std::memory_order_release);
    const float wanted = g_wanted.load(std::memory_order_relaxed);
    const unsigned distance = g_distance.load(std::memory_order_relaxed);
    if (wanted != widening || distance != 1 || !g_camera_distances.empty())
        rescale_cameras(wanted / widening, distance);
    if (wanted != widening) {
        g_widening.store(wanted, std::memory_order_relaxed);
        g_current.store(wanted, std::memory_order_relaxed);
    }
    return drawn;
}

// The game's own frame skipping, undone: LAN play with the fullest screens sets
// the display to draw on every second pass of the main loop (RaceApp::calc,
// 801CD9A4) to spare the console's GPU; its logic runs on every pass either
// way.
void draw_every_tick() {
    const uint32_t at = places().display, display = at ? rt::peek32(at) : 0;  // (0: this build's isn't known)
    if (display && rt::peek32(display + kDrawInterval) > 1) rt::poke32(display + kDrawInterval, 1);
}

std::span<const rt::Provided> replacements() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kReplacements, at);
}
std::span<const rt::Provided> wrappers() {
    static std::vector<rt::Provided> at;
    return build::resolve(kWrappers, at);
}

}  // namespace mkdd::enhance


